#include "pcfx_machine.h"

#include <stdlib.h>
#include <string.h>

#define PCFX_RAM_BASE UINT32_C(0x00000000)
/* The pinned reference ignores data stores in this window. */
#define PCFX_IGNORED_BASE UINT32_C(0xf8000000)
#define PCFX_IGNORED_SIZE UINT32_C(0x07f00000)
/* Above RAM, the pinned reference reads all ones and ignores stores. */
#define PCFX_OPEN_BASE UINT32_C(0x00200000)
#define PCFX_OPEN_SIZE UINT32_C(0x00e00000)
#define PCFX_INTERNAL_BASE UINT32_C(0xe0000000)
#define PCFX_INTERNAL_SIZE UINT32_C(0x08000000)
#define PCFX_EXTERNAL_BASE UINT32_C(0xe8000000)
#define PCFX_EXTERNAL_SIZE UINT32_C(0x02000000)
#define PCFX_UNUSED_BASE UINT32_C(0xea000000)
#define PCFX_UNUSED_SIZE UINT32_C(0x06000000)
#define PCFX_DIAG_ROM_ENTRY UINT32_C(0xfffffff0)
#define PCFX_DIAG_ROM_CODE UINT32_C(0xfff01000)
#define PCFX_DIAG_MARKER_ADDRESS UINT32_C(0x00008000)
#define PCFX_DIAG_MARKER UINT32_C(0x50465821)
#define PCFX_PORT_RAINBOW UINT32_C(0x0200)
#define PCFX_PORT_RAINBOW_SIZE UINT32_C(0x0018)
#define PCFX_PORT_VDC_A UINT32_C(0x0400)
#define PCFX_PORT_VDC_B UINT32_C(0x0500)
#define PCFX_PORT_KING_SELECT UINT32_C(0x0600)
#define PCFX_PORT_KING_DATA UINT32_C(0x0604)
#define PCFX_PORT_VCE_SELECT UINT32_C(0x0300)
#define PCFX_PORT_VCE_DATA UINT32_C(0x0304)
#define PCFX_PORT_BUS_RESET UINT32_C(0x0700)
#define PCFX_PORT_BACKUP_CONTROL UINT32_C(0x0c80)
#define PCFX_PORT_PSG_BASE UINT32_C(0x0100)
#define PCFX_PORT_SOUND_SIZE UINT32_C(0x0040)
#define PCFX_PORT_PAD_CONTROL UINT32_C(0x0000)
#define PCFX_PORT_PAD_LOW UINT32_C(0x0040)
#define PCFX_PORT_PAD_HIGH UINT32_C(0x0042)
#define PCFX_PORT_IRQ_PENDING UINT32_C(0x0e00)
#define PCFX_PORT_IRQ_MASK UINT32_C(0x0e40)
#define PCFX_PORT_IRQ_PRIORITY_LOW UINT32_C(0x0e80)
#define PCFX_PORT_IRQ_PRIORITY_HIGH UINT32_C(0x0ec0)
#define PCFX_PORT_TIMER_CONTROL UINT32_C(0x0f00)
#define PCFX_PORT_TIMER_PERIOD UINT32_C(0x0f80)
#define PCFX_PORT_TIMER_COUNTER UINT32_C(0x0fc0)
#define PCFX_TIMER_ENABLE UINT8_C(0x01)
#define PCFX_TIMER_RUN UINT8_C(0x02)
#define PCFX_TIMER_REQUEST UINT8_C(0x04)
/* Master clock ticks in one timer tick. */
#define PCFX_TIMER_TICK_CLOCKS UINT32_C(15)
/* The timer's bit in the controller's mask and pending registers. */
#define PCFX_IRQ_TIMER UINT16_C(0x0040)
#define PCFX_IRQ_MASK_BITS UINT16_C(0x007f)
#define PCFX_IRQ_VDC_A UINT16_C(0x0008)
#define PCFX_IRQ_VDC_B UINT16_C(0x0002)
#define PCFX_IRQ_PAD UINT16_C(0x0010)
/* Master clock ticks from starting a pad scan to its latch. */
#define PCFX_PAD_SCAN_CLOCKS UINT32_C(1536)
#define PCFX_PAD_SCAN_START UINT32_C(0x01)
#define PCFX_PAD_SCAN_DONE UINT32_C(0x0008)
/* Video controller control bit 3 and status bit 5: vertical blank. */
#define PCFX_VDC_BLANK_ENABLE UINT16_C(0x0008)
#define PCFX_VDC_BLANK_STATUS UINT8_C(0x20)
#define PCFX_VCE_NEUTRAL_CHROMA UINT16_C(0x0088)
#define PCFX_PSG_FREQUENCY_BASE UINT16_C(0x0080)
#define PCFX_PAD_KOEND UINT16_C(0x0008)
#define PCFX_PAD_INPUT_CONTROL UINT16_C(0x0007)
#define PCFX_KING_SCSI_DATA UINT8_C(0x00)
#define PCFX_KING_SCSI_INITIATE UINT8_C(0x01)
#define PCFX_KING_SCSI_MODE UINT8_C(0x02)
#define PCFX_KING_SCSI_STATUS UINT8_C(0x05)
#define PCFX_KING_ACK UINT8_C(0x10)
#define PCFX_KING_SELECT UINT8_C(0x04)
#define PCFX_DIAG_PAD_SCAN_DELAY 4U

#define PCFX_SYSREG_EIPC 0U
#define PCFX_SYSREG_EIPSW 1U
#define PCFX_SYSREG_FEPC 2U
#define PCFX_SYSREG_FEPSW 3U
#define PCFX_SYSREG_ECR 4U
#define PCFX_SYSREG_PSW 5U
#define PCFX_SYSREG_PIR 6U
#define PCFX_SYSREG_TKCW 7U
#define PCFX_SYSREG_CHCW 24U
#define PCFX_SYSREG_ADDTRE 25U
#define PCFX_PSW_ZERO UINT32_C(0x00000001)
#define PCFX_PSW_SIGN UINT32_C(0x00000002)
#define PCFX_PSW_OVERFLOW UINT32_C(0x00000004)
#define PCFX_PSW_CARRY UINT32_C(0x00000008)
#define PCFX_PSW_FLAGS UINT32_C(0x0000000f)
#define PCFX_PSW_ID UINT32_C(0x00001000)
#define PCFX_PSW_AE UINT32_C(0x00002000)
#define PCFX_PSW_EP UINT32_C(0x00004000)
#define PCFX_PSW_NP UINT32_C(0x00008000)
#define PCFX_PSW_LEVEL_SHIFT 16U
#define PCFX_PSW_LEVEL UINT32_C(0x000f0000)
#define PCFX_PSW_WRITABLE UINT32_C(0x000ff3ff)
#define PCFX_CACHE_STORED UINT32_C(0x00000002)
#define PCFX_CACHE_COMMAND UINT32_C(0x00000031)
#define PCFX_CACHE_DUMP UINT32_C(0x00000010)
#define PCFX_CACHE_RESTORE UINT32_C(0x00000020)

struct pcfx_diagnostic {
    struct pcfx_machine machine;
    uint8_t *rom;
    uint8_t track[PCFX_DIAG_TRACK_SIZE];
    bool track_loaded;
    enum pcfx_diag_guest guest;
    enum pcfx_diag_phase phase;
    enum pcfx_diag_fault diagnostic_fault;
    uint64_t guest_work;
    uint32_t data_delay_remaining;
    uint64_t command_accepted_guest_work;
    uint64_t first_data_guest_work;
    uint8_t king_selected;
    uint8_t king_data;
    uint8_t king_control;
    uint8_t king_mode;
    uint8_t command_bytes[6];
    uint8_t command_byte_count;
    uint8_t completion_status;
    uint8_t completion_message;
    bool req;
    bool ack;
    bool ack_pending;
    bool read_pending;
    bool command_write_pending;
    uint8_t pending_bus_byte;
    uint32_t guest_sector_bytes;
    uint32_t acknowledged_sector_bytes;
    uint32_t irq_assertions;
    uint32_t irq_acknowledgements;
    bool irq_asserted;
    bool irq_clear_during_data;
    bool irq_asserted_for_status;
    bool irq_cleared_by_register_ack;
    uint32_t request_assertions;
    uint32_t acknowledge_rises;
    uint32_t acknowledge_falls;
    uint32_t invalid_handshakes;
    enum pcfx_diag_phase phase_order[6];
    uint8_t phase_order_count;
    uint16_t vce_select;
    uint16_t vce_palette[512];
    uint16_t vce_palette_offset;
    uint16_t vce_picture_mode;
    uint16_t palette_entry_zero;
    uint8_t psg_select;
    uint8_t psg_register[10];
    uint8_t psg_waveform[32];
    uint8_t psg_wave_index;
    uint8_t psg_waveform_first_sample;
    uint16_t psg_frequency;
    uint32_t psg_phase;
    uint8_t psg_control;
    uint8_t psg_channel_balance;
    uint8_t psg_master_balance;
    uint32_t pad_live;
    uint16_t pad_control;
    uint16_t pad_latched_low;
    uint16_t pad_latched_high;
    uint32_t pad_scans;
    uint16_t pad_low[3];
    uint16_t pad_high[3];
    bool pad_scanning;
    bool pad_complete;
    bool pad_status_acknowledged;
    bool pad_read_low;
    bool pad_read_high;
    uint32_t pad_status_acknowledgements;
    uint32_t pad_work_remaining;
    uint32_t last_video_scan;
    uint32_t last_audio_scan;
    uint32_t frame[PCFX_DIAG_FRAME_WIDTH * PCFX_DIAG_FRAME_HEIGHT];
    int16_t pcm[PCFX_DIAG_PCM_FRAMES * 2U];
};

static bool span_fits(uint32_t address,
                      size_t width,
                      uint32_t base,
                      uint32_t size)
{
    uint32_t offset;
    if (address < base) {
        return false;
    }
    offset = address - base;
    return offset <= size && width <= (size_t)(size - offset);
}

static bool span_is_mapped(const struct pcfx_machine *machine,
                           uint32_t address,
                           size_t width)
{
    return span_fits(address, width, PCFX_RAM_BASE, PCFX_RAM_SIZE) ||
           (span_fits(address, width, PCFX_ROM_BASE, PCFX_ROM_SIZE) &&
            machine->rom_size == PCFX_ROM_SIZE);
}

static bool read_bus(const struct pcfx_machine *machine,
                     uint32_t address,
                     size_t width,
                     uint32_t *value)
{
    const uint8_t *bytes;
    size_t offset;
    size_t index;
    uint32_t assembled = 0U;
    if (machine == NULL || value == NULL ||
        !span_is_mapped(machine, address, width)) {
        return false;
    }
    if (address < PCFX_RAM_SIZE) {
        bytes = machine->ram;
        offset = (size_t)address;
    } else {
        bytes = machine->rom;
        offset = (size_t)(address - PCFX_ROM_BASE);
    }
    for (index = 0U; index < width; ++index) {
        assembled |= (uint32_t)bytes[offset + index]
                     << (unsigned)(index * 8U);
    }
    *value = assembled;
    return true;
}

/* Stores 1, 2 or 4 little-endian bytes, checking the whole span first. */
static bool write_ram(struct pcfx_machine *machine,
                      uint32_t address,
                      size_t width,
                      uint32_t value)
{
    size_t offset;
    size_t index;
    if (machine == NULL ||
        !span_fits(address, width, PCFX_RAM_BASE, PCFX_RAM_SIZE)) {
        return false;
    }
    offset = (size_t)address;
    for (index = 0U; index < width; ++index) {
        machine->ram[offset + index] =
            (uint8_t)((value >> (unsigned)(index * 8U)) & UINT32_C(0xff));
    }
    return true;
}

/* Backup memory is byte-wide on a 16-bit bus: each byte answers at an even
 * address and repeats every 0x10000. The odd address reaches the same byte in
 * the external memory and nothing in the internal one. */
static size_t backup_index(uint32_t address)
{
    return (size_t)((address >> 1) & (PCFX_BACKUP_SIZE - 1U));
}

/* A word load is two halfword accesses, each with a zero upper byte. */
static bool read_backup(const struct pcfx_machine *machine,
                        uint32_t address,
                        uint32_t width,
                        uint32_t *value)
{
    const uint8_t *bytes;
    bool internal =
        span_fits(address, width, PCFX_INTERNAL_BASE, PCFX_INTERNAL_SIZE);
    if (internal) {
        bytes = machine->backup_internal;
    } else if (span_fits(address, width, PCFX_EXTERNAL_BASE,
                         PCFX_EXTERNAL_SIZE)) {
        bytes = machine->backup_external;
    } else {
        return false;
    }
    if (internal && width == 1U && (address & 1U) != 0U) {
        *value = UINT32_C(0xff);
        return true;
    }
    *value = bytes[backup_index(address)];
    if (width == 4U) {
        *value |= (uint32_t)bytes[backup_index(address + 2U)] << 16;
    }
    return true;
}

/* A store keeps the low byte of each halfword, and only while enabled. A
 * disabled store succeeds and changes nothing. */
static bool write_backup(struct pcfx_machine *machine,
                         uint32_t address,
                         uint32_t width,
                         uint32_t value)
{
    uint8_t *bytes;
    unsigned enable;
    bool internal =
        span_fits(address, width, PCFX_INTERNAL_BASE, PCFX_INTERNAL_SIZE);
    if (internal) {
        bytes = machine->backup_internal;
        enable = 1U;
    } else if (span_fits(address, width, PCFX_EXTERNAL_BASE,
                         PCFX_EXTERNAL_SIZE)) {
        bytes = machine->backup_external;
        enable = 2U;
    } else {
        return false;
    }
    if ((machine->backup_control & enable) == 0U ||
        (internal && width == 1U && (address & 1U) != 0U)) {
        return true;
    }
    bytes[backup_index(address)] = (uint8_t)(value & UINT32_C(0xff));
    if (width == 4U) {
        bytes[backup_index(address + 2U)] =
            (uint8_t)((value >> 16) & UINT32_C(0xff));
    }
    return true;
}

/* Loads, stores and port instructions encode their width in the low two
 * opcode bits (byte, halfword, unused, word). */
static uint32_t access_width(unsigned opcode)
{
    unsigned size = opcode & 3U;
    return size == 0U ? 1U : size == 1U ? 2U : 4U;
}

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

/* Brings the raster up to a clock one line at a time, latching each enabled
 * vertical blank it passes. Every raster advance in the machine goes through
 * here, so none is missed. */
static void advance_display(struct pcfx_machine *machine, uint64_t clock)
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

/* Where a readable KING register is kept and which of its bits exist. */
static uint32_t *king_kept_register(struct pcfx_machine *machine,
                                    uint32_t *mask)
{
    *mask = UINT32_C(0xffffffff);
    switch (machine->king_select) {
    case 0x09U:
        *mask = UINT32_C(0x3ffff);
        return &machine->king_dma_address;
    case 0x0aU:
        *mask = UINT32_C(0x3fffe);
        return &machine->king_dma_size;
    case 0x0cU:
        return &machine->king_read_address;
    case 0x0dU:
        return &machine->king_write_address;
    case 0x0fU:
        return &machine->king_page_setting;
    case 0x10U:
        *mask = UINT32_C(0xffff);
        return &machine->king_background_mode;
    case 0x15U:
        *mask = UINT32_C(1);
        return &machine->king_program_control;
    default:
        return NULL;
    }
}

/* A KING data read of a kept register. The page setting and microprogram
 * control read their low half from either port. Register 0x0B is the transfer
 * interrupt flag, clear since starting a transfer stops the guest. Register
 * 0x53, the sound playback status, and numbers above 0x10 with no readable
 * register have nothing to report: starting playback and its interrupt enables
 * are refused. */
static bool read_king_register(struct pcfx_machine *machine,
                               bool high,
                               uint32_t *value)
{
    uint32_t mask;
    const uint32_t *kept = king_kept_register(machine, &mask);
    if (machine->king_select == 0x0bU ||
        (machine->king_select > 0x10U && machine->king_select != 0x15U)) {
        *value = 0U;
        return true;
    }
    if (kept == NULL) {
        return false;
    }
    if (machine->king_select == 0x0fU || machine->king_select == 0x15U) {
        high = false;
    }
    *value = (*kept >> (high ? 16U : 0U)) & UINT32_C(0xffff);
    return true;
}

/* Keeps one half of a readable KING register. */
static void keep_king_register(struct pcfx_machine *machine,
                               bool high,
                               uint32_t value)
{
    uint32_t mask;
    uint32_t *kept = king_kept_register(machine, &mask);
    unsigned shift = high ? 16U : 0U;
    if (kept != NULL) {
        *kept = ((*kept & ~(UINT32_C(0xffff) << shift)) | (value << shift)) &
                mask;
    }
}

/* A KING memory address after one access: only its low 17 bits move by the
 * signed step in bits 18 to 27, so a run stays in its half page. */
static uint32_t next_king_address(uint32_t address)
{
    uint32_t step = (address >> 18) & UINT32_C(0x3ff);
    if ((step & UINT32_C(0x200)) != 0U) {
        step -= UINT32_C(0x400);
    }
    return (address & ~UINT32_C(0x1ffff)) |
           ((address + step) & UINT32_C(0x1ffff));
}

/* The halfword a KING memory address names: page in bit 31, index in bits 0
 * to 17. */
static uint16_t *king_halfword(struct pcfx_machine *machine, uint32_t address)
{
    return &machine->king_memory[address >> 31]
                                [address & (PCFX_KING_PAGE_HALFWORDS - 1U)];
}

/* Status byte a command needing a disc gets from the closed, empty drive:
 * check condition. Its sense is not ready, no disc. */
#define PCFX_DRIVE_NO_MEDIUM_STATUS UINT8_C(0x02)
#define PCFX_DRIVE_SEL UINT8_C(0x04)
#define PCFX_DRIVE_ATN UINT8_C(0x02)
#define PCFX_DRIVE_ACK UINT8_C(0x10)
#define PCFX_DRIVE_RST UINT8_C(0x80)
/* Bits of the console control byte that read back. */
#define PCFX_DRIVE_CONSOLE_BITS UINT8_C(0x97)

static void drive_report_status(struct pcfx_drive *drive, uint8_t status)
{
    drive->phase = PCFX_DRIVE_STATUS;
    drive->data = status;
    drive->req = true;
}

/* Runs a complete command block: every command that needs a disc, and request
 * sense. Any other command is not modeled and is refused. */
static bool drive_dispatch(struct pcfx_drive *drive)
{
    switch (drive->command[0]) {
    case 0x00U: case 0x08U: case 0x0bU: case 0x1bU:
    case 0x25U: case 0x28U: case 0x2bU: case 0x34U:
    case 0x42U: case 0x43U: case 0x44U: case 0x45U:
    case 0x47U: case 0x48U: case 0x49U: case 0x4bU:
    case 0xa5U: case 0xa8U: case 0xa9U: case 0xd2U:
    case 0xd8U: case 0xd9U: case 0xdaU: case 0xdbU:
    case 0xdcU: case 0xddU: case 0xdeU:
        drive->sense_key = 0x02U;  /* not ready */
        drive->sense_code = 0x0bU; /* no disc */
        drive_report_status(drive, PCFX_DRIVE_NO_MEDIUM_STATUS);
        return true;
    case 0x03U: /* request sense */
        memset(drive->reply, 0, sizeof(drive->reply));
        drive->reply[0] = 0x70U;
        drive->reply[2] = drive->sense_key;
        drive->reply[7] = 0x0aU;
        drive->reply[12] = drive->sense_code;
        drive->sense_key = 0U;
        drive->sense_code = 0U;
        drive->phase = PCFX_DRIVE_DATA_IN;
        drive->data = drive->reply[0];
        drive->reply_position = 1U;
        drive->req = true;
        return true;
    default:
        return false;
    }
}

static uint8_t drive_command_size(uint8_t operation)
{
    unsigned group = (unsigned)operation >> 4;
    if (group <= 1U) {
        return 6U;
    }
    return group == 0xaU || group == 0xbU ? 12U : 10U;
}

/* One evaluation of the bus after a console write: at most one handshake edge
 * or phase change. The drive answers at once. */
static bool drive_advance(struct pcfx_drive *drive)
{
    bool ack = (drive->control & PCFX_DRIVE_ACK) != 0U;

    if (drive->phase == PCFX_DRIVE_BUS_FREE) {
        if ((drive->control & PCFX_DRIVE_SEL) != 0U) {
            drive->phase = PCFX_DRIVE_COMMAND;
            drive->req = true;
        }
        return true;
    }
    if (drive->req) {
        if (ack) {
            if (drive->phase == PCFX_DRIVE_COMMAND) {
                drive->command[drive->command_length++] = drive->data;
            }
            drive->req = false;
        }
        return true;
    }
    if (ack) {
        return true;
    }
    /* The console released ACK: the drive asks for, or offers, what is next. */
    switch (drive->phase) {
    case PCFX_DRIVE_COMMAND:
        if (drive->command_length != 0U &&
            drive->command_length >= drive_command_size(drive->command[0])) {
            drive->command_length = 0U;
            return drive_dispatch(drive);
        }
        drive->req = true;
        break;
    case PCFX_DRIVE_DATA_IN:
        if (drive->reply_position >= PCFX_DRIVE_SENSE_SIZE) {
            drive_report_status(drive, 0U); /* good */
        } else {
            drive->data = drive->reply[drive->reply_position++];
            drive->req = true;
        }
        break;
    case PCFX_DRIVE_STATUS:
        drive->phase = PCFX_DRIVE_MESSAGE_IN;
        drive->data = 0U; /* command complete */
        drive->req = true;
        break;
    case PCFX_DRIVE_MESSAGE_IN:
        drive->phase = PCFX_DRIVE_BUS_FREE;
        break;
    case PCFX_DRIVE_BUS_FREE:
        break;
    }
    return true;
}

/* A KING data write to the drive's registers 0x00 to 0x03: data lines,
 * console control, mode and expected phase. Their high halves do nothing, and
 * while RST is held only the control register listens. */
static bool write_drive_register(struct pcfx_drive *drive,
                                 unsigned select,
                                 bool high,
                                 uint32_t value)
{
    bool reset_held = (drive->control & PCFX_DRIVE_RST) != 0U;
    if (high) {
        return true;
    }
    if (select == 1U) {
        if ((value & PCFX_DRIVE_RST) != 0U) {
            /* SEL and ACK keep their levels. */
            drive->control |= PCFX_DRIVE_RST;
            drive->console = PCFX_DRIVE_RST;
            if (!reset_held) {
                drive->data = 0U;
                drive->mode = 0U;
                drive->expected_phase = 0U;
                drive->command_length = 0U;
                drive->phase = PCFX_DRIVE_BUS_FREE;
                drive->req = false;
                return true;
            }
        } else if ((value & PCFX_DRIVE_ATN) != 0U) {
            return false;
        } else {
            drive->control =
                (uint8_t)(value & (PCFX_DRIVE_SEL | PCFX_DRIVE_ACK));
            drive->console = (uint8_t)(value & PCFX_DRIVE_CONSOLE_BITS);
        }
        return drive_advance(drive);
    }
    if (reset_held) {
        return true;
    }
    if (select == 0U) {
        drive->data = (uint8_t)(value & UINT32_C(0xff));
    } else if (select == 2U) {
        /* DMA mode brings interrupts and transfers. */
        if ((value & UINT32_C(0x02)) != 0U) {
            return false;
        }
        drive->mode = (uint8_t)(value & UINT32_C(0xff));
    } else {
        drive->expected_phase = (uint8_t)(value & UINT32_C(0x07));
    }
    return drive_advance(drive);
}

/* BSY, REQ, MSG, C/D and I/O from the drive with SEL and RST from the
 * console, as the guest reads them. */
static uint32_t drive_lines(const struct pcfx_drive *drive)
{
    static const uint8_t phase_lines[] = {
        0x00U,                 /* bus free */
        0x40U | 0x08U,         /* command: BSY, C/D */
        0x40U | 0x04U,         /* data in: BSY, I/O */
        0x40U | 0x0cU,         /* status: BSY, C/D, I/O */
        0x40U | 0x10U | 0x0cU  /* message in: BSY, MSG, C/D, I/O */
    };
    uint32_t lines = phase_lines[drive->phase];
    if ((drive->control & PCFX_DRIVE_SEL) != 0U) {
        lines |= 0x02U;
    }
    if (drive->req) {
        lines |= 0x20U;
    }
    return lines | (uint32_t)(drive->control & PCFX_DRIVE_RST);
}

/* A KING data read of the drive's registers 0x00 to 0x07. With no transfer the
 * received data byte is 0, and no drive interrupt is ever pending. */
static uint32_t read_drive_register(const struct pcfx_drive *drive,
                                    unsigned select,
                                    bool high)
{
    uint32_t status;
    switch (select) {
    case 0x00U:
        return drive->data;
    case 0x01U:
        return high ? 0U : drive->console;
    case 0x02U:
        return high ? 0U : drive->mode;
    case 0x03U:
        return high ? 0U : drive->expected_phase;
    case 0x04U:
        return high ? 0U : drive_lines(drive);
    case 0x05U:
        /* ACK, and whether I/O, C/D and MSG are as expected. */
        if (high || (drive->control & PCFX_DRIVE_RST) != 0U) {
            return 0U;
        }
        status = (drive->control & PCFX_DRIVE_ACK) != 0U ? 0x01U : 0U;
        if (((drive_lines(drive) >> 2) & 7U) == drive->expected_phase) {
            status |= 0x08U;
        }
        return status;
    case 0x07U: /* interrupt acknowledge */
        return UINT32_C(0xff);
    default: /* 0x06, the received data byte */
        return 0U;
    }
}

static uint32_t timer_period_clocks(const struct pcfx_machine *machine)
{
    uint32_t ticks = machine->timer_period != 0U
                         ? (uint32_t)machine->timer_period
                         : UINT32_C(0x10000);
    return ticks * PCFX_TIMER_TICK_CLOCKS;
}

/* Counts the running period down to the current clock. Any elapsed span costs
 * the same, and a stopped timer only remembers the clock. */
static void advance_timer(struct pcfx_machine *machine)
{
    uint64_t elapsed = machine->clock - machine->timer_clock;
    uint32_t period;
    machine->timer_clock = machine->clock;
    if ((machine->timer_control & PCFX_TIMER_RUN) == 0U) {
        return;
    }
    if (elapsed < machine->timer_counter) {
        machine->timer_counter -= (uint32_t)elapsed;
        return;
    }
    period = timer_period_clocks(machine);
    machine->timer_counter =
        period - (uint32_t)((elapsed - machine->timer_counter) % period);
    if ((machine->timer_control & PCFX_TIMER_ENABLE) != 0U) {
        machine->timer_control |= PCFX_TIMER_REQUEST;
    }
}

/* Latches every pad scan whose time has come and clears its start bit. */
static void advance_pads(struct pcfx_machine *machine)
{
    for (unsigned port = 0U; port < 2U; ++port) {
        struct pcfx_pad_scan *scan = &machine->pad_scan[port];
        if (scan->done_clock != 0U && machine->clock >= scan->done_clock) {
            scan->done_clock = 0U;
            scan->latched = true;
            scan->control &= (uint8_t)~PCFX_PAD_SCAN_START;
        }
    }
}

/* A scan starts when the start bit goes from clear to set. */
static void write_pad_control(struct pcfx_machine *machine,
                              unsigned port,
                              uint32_t value)
{
    struct pcfx_pad_scan *scan = &machine->pad_scan[port];
    advance_pads(machine);
    if ((value & PCFX_PAD_SCAN_START) != 0U &&
        (scan->control & PCFX_PAD_SCAN_START) == 0U) {
        scan->done_clock = machine->clock + PCFX_PAD_SCAN_CLOCKS;
    }
    scan->control = (uint8_t)(value & UINT32_C(0x7));
}

/* The sources' bits in the controller's mask and pending registers. */
static const uint16_t irq_sources[4] = {PCFX_IRQ_TIMER, PCFX_IRQ_PAD,
                                        PCFX_IRQ_VDC_A, PCFX_IRQ_VDC_B};

static uint16_t irq_pending(const struct pcfx_machine *machine)
{
    uint16_t pending = 0U;
    if ((machine->timer_control & PCFX_TIMER_REQUEST) != 0U) {
        pending |= PCFX_IRQ_TIMER;
    }
    if (machine->pad_scan[0].latched || machine->pad_scan[1].latched) {
        pending |= PCFX_IRQ_PAD;
    }
    if ((machine->vdc[0].status & PCFX_VDC_BLANK_STATUS) != 0U) {
        pending |= PCFX_IRQ_VDC_A;
    }
    if ((machine->vdc[1].status & PCFX_VDC_BLANK_STATUS) != 0U) {
        pending |= PCFX_IRQ_VDC_B;
    }
    return pending;
}

/* A source's level, 8 to 15, from its three priority bits: the timer's and the
 * pads' in the second priority register, the video controllers' in the
 * first. */
static unsigned irq_level(const struct pcfx_machine *machine, uint16_t source)
{
    unsigned priority =
        source == PCFX_IRQ_TIMER
            ? (unsigned)machine->irq_priority[1] >> 6
        : source == PCFX_IRQ_PAD
            ? (unsigned)machine->irq_priority[1]
            : (unsigned)machine->irq_priority[0] >>
                  (source == PCFX_IRQ_VDC_A ? 9U : 3U);
    return 8U + (priority & 7U);
}

/* Whether the mask and PSW would accept an interrupt from a source now. */
static bool irq_source_accepted(const struct pcfx_machine *machine,
                                uint16_t source)
{
    uint32_t psw = machine->system_register[PCFX_SYSREG_PSW];
    return (machine->irq_mask & source) == 0U &&
           (psw & (PCFX_PSW_NP | PCFX_PSW_EP | PCFX_PSW_ID)) == 0U &&
           irq_level(machine, source) >=
               (unsigned)((psw & PCFX_PSW_LEVEL) >> PCFX_PSW_LEVEL_SHIFT);
}

/* The highest level of the pending sources accepted now, or 0. */
static unsigned irq_accepted_level(const struct pcfx_machine *machine)
{
    uint16_t pending = irq_pending(machine);
    unsigned level = 0U;
    for (size_t index = 0U; index < 4U; ++index) {
        uint16_t source = irq_sources[index];
        if ((pending & source) != 0U &&
            irq_source_accepted(machine, source) &&
            irq_level(machine, source) > level) {
            level = irq_level(machine, source);
        }
    }
    return level;
}

/* The next clock at which a source that would be accepted raises its
 * request, or UINT64_MAX when none can. */
static uint64_t irq_next_wake(const struct pcfx_machine *machine)
{
    uint64_t wake = UINT64_MAX;
    if ((machine->timer_control &
         (PCFX_TIMER_RUN | PCFX_TIMER_ENABLE | PCFX_TIMER_REQUEST)) ==
            (PCFX_TIMER_RUN | PCFX_TIMER_ENABLE) &&
        irq_source_accepted(machine, PCFX_IRQ_TIMER)) {
        wake = machine->clock + machine->timer_counter;
    }
    for (unsigned port = 0U; port < 2U; ++port) {
        uint64_t done = machine->pad_scan[port].done_clock;
        if (done != 0U && done < wake &&
            irq_source_accepted(machine, PCFX_IRQ_PAD)) {
            wake = done;
        }
    }
    for (unsigned chip = 0U; chip < 2U; ++chip) {
        const struct pcfx_vdc *vdc = &machine->vdc[chip];
        struct pcfx_video_raster raster = machine->video_raster;
        if ((vdc->control & PCFX_VDC_BLANK_ENABLE) == 0U ||
            !irq_source_accepted(machine,
                                 chip == 0U ? PCFX_IRQ_VDC_A
                                            : PCFX_IRQ_VDC_B)) {
            continue;
        }
        /* The blank line comes at most once per frame. */
        for (uint32_t step = 0U; step < 2U * PCFX_FRAME_LINES; ++step) {
            advance_video(&raster, raster.line_start + PCFX_LINE_CLOCKS);
            if (vdc_blanks_here(vdc, &raster)) {
                if (raster.line_start < wake) {
                    wake = raster.line_start;
                }
                break;
            }
        }
    }
    return wake;
}

/* NEC maskable interrupt entry. The current PC is the next instruction; the
 * arithmetic flags stay. Entry costs no time, as in the pinned reference. */
static void enter_interrupt(struct pcfx_machine *machine, unsigned level)
{
    uint32_t code = UINT32_C(0xfe00) + (uint32_t)level * 16U;
    uint32_t psw = machine->system_register[PCFX_SYSREG_PSW];
    uint32_t next_level = level < 15U ? level + 1U : 15U;
    machine->system_register[PCFX_SYSREG_EIPC] = machine->pc;
    machine->system_register[PCFX_SYSREG_EIPSW] =
        pcfx_machine_read_system_register(machine, PCFX_SYSREG_PSW);
    machine->system_register[PCFX_SYSREG_ECR] =
        (machine->system_register[PCFX_SYSREG_ECR] & UINT32_C(0xffff0000)) |
        code;
    psw &= ~(PCFX_PSW_AE | PCFX_PSW_LEVEL);
    machine->system_register[PCFX_SYSREG_PSW] =
        psw | PCFX_PSW_EP | PCFX_PSW_ID |
        (next_level << PCFX_PSW_LEVEL_SHIFT);
    machine->pc = UINT32_C(0xffff0000) | code;
    machine->halted = false;
}

/* The controller and timer registers, halfword only. */
static bool read_system_port(const struct pcfx_machine *machine,
                             uint32_t address,
                             uint32_t *value)
{
    switch (address) {
    case PCFX_PORT_IRQ_PENDING:
        *value = irq_pending(machine);
        return true;
    case PCFX_PORT_IRQ_MASK:
        *value = machine->irq_mask;
        return true;
    case PCFX_PORT_IRQ_PRIORITY_LOW:
    case PCFX_PORT_IRQ_PRIORITY_HIGH:
        *value = machine->irq_priority[address == PCFX_PORT_IRQ_PRIORITY_HIGH];
        return true;
    case PCFX_PORT_TIMER_CONTROL:
        *value = machine->timer_control;
        return true;
    case PCFX_PORT_TIMER_PERIOD:
        *value = machine->timer_period;
        return true;
    case PCFX_PORT_TIMER_COUNTER:
        *value = ((machine->timer_counter + PCFX_TIMER_TICK_CLOCKS - 1U) /
                  PCFX_TIMER_TICK_CLOCKS) &
                 UINT32_C(0xffff);
        return true;
    default:
        return false;
    }
}

/* Pending and the counter are read only. Priorities are kept only while every
 * source is masked. Starting the timer loads a full period. */
static bool write_system_port(struct pcfx_machine *machine,
                              uint32_t address,
                              uint32_t value)
{
    switch (address) {
    case PCFX_PORT_IRQ_MASK:
        machine->irq_mask = (uint16_t)(value & PCFX_IRQ_MASK_BITS);
        return true;
    case PCFX_PORT_IRQ_PRIORITY_LOW:
    case PCFX_PORT_IRQ_PRIORITY_HIGH:
        if (machine->irq_mask == PCFX_IRQ_MASK_BITS) {
            bool high = address == PCFX_PORT_IRQ_PRIORITY_HIGH;
            machine->irq_priority[high] =
                (uint16_t)(value & (high ? UINT32_C(0x1ff) : UINT32_C(0xfff)));
        }
        return true;
    case PCFX_PORT_TIMER_CONTROL:
        if ((value & PCFX_TIMER_RUN) != 0U &&
            (machine->timer_control & PCFX_TIMER_RUN) == 0U) {
            machine->timer_counter = timer_period_clocks(machine);
        }
        machine->timer_control = (uint8_t)(value & UINT32_C(0x7));
        return true;
    case PCFX_PORT_TIMER_PERIOD:
        machine->timer_period = (uint16_t)(value & UINT32_C(0xffff));
        return true;
    default:
        return false;
    }
}

/* Ports read while no device callbacks are attached. The only video controller
 * status bit that can be set is vertical blank, with its enable on; the others
 * need an enable, a transfer or a VRAM read that stops the guest. A read clears
 * it and releases the controller's interrupt line. The encoder status carries the
 * selected register in its low bits; forming it moves the raster up to the
 * current clock. KING sub-channel data is constantly zero: no medium delivers
 * any, and enabling its capture stays refused. Every KING interrupt source
 * needs an enable, a transfer or a disc, all of which stop, so the KING status
 * is the selected register number alone. */
static bool read_builtin_port(struct pcfx_machine *machine,
                              uint32_t address,
                              uint32_t width,
                              uint32_t *value)
{
    switch (address) {
    /* An idle console with no controller: the status shows a finished scan,
     * whose data is zero. Reading the low data half acknowledges it. */
    case PCFX_PORT_PAD_CONTROL:
    case PCFX_PORT_PAD_CONTROL + 0x80U:
        advance_pads(machine);
        *value = machine->pad_scan[address >> 7].latched ? PCFX_PAD_SCAN_DONE
                                                         : 0U;
        return width == 2U;
    case PCFX_PORT_PAD_LOW:
    case PCFX_PORT_PAD_LOW + 0x80U:
        if (width != 2U) {
            return false;
        }
        advance_pads(machine);
        machine->pad_scan[address >> 7].latched = false;
        *value = 0U;
        return true;
    case PCFX_PORT_PAD_HIGH:
    case PCFX_PORT_PAD_HIGH + 0x80U:
        *value = 0U;
        return width == 2U;
    case PCFX_PORT_VCE_SELECT:
        if (width != 2U) {
            return false;
        }
        advance_display(machine, machine->clock);
        *value = (uint32_t)pcfx_video_status(&machine->video_raster,
                                             machine->clock) |
                 machine->video_select;
        return true;
    case PCFX_PORT_VDC_A:
    case PCFX_PORT_VDC_B: {
        struct pcfx_vdc *vdc = &machine->vdc[address == PCFX_PORT_VDC_B];
        advance_display(machine, machine->clock);
        *value = vdc->status;
        vdc->status = 0U;
        return true;
    }
    case PCFX_PORT_KING_SELECT:
        if (width != 2U) {
            return false;
        }
        *value = machine->king_select;
        return true;
    case PCFX_PORT_KING_DATA - 2U: /* drive lines; no sub-channel data */
        *value = drive_lines(&machine->drive);
        return true;
    case PCFX_PORT_KING_DATA:
    case PCFX_PORT_KING_DATA + 2U:
        if (machine->king_select <= 0x07U) {
            *value = read_drive_register(&machine->drive, machine->king_select,
                                         address != PCFX_PORT_KING_DATA);
            return true;
        }
        if (machine->king_select == 0x08U) {
            *value = 0U;
            return true;
        }
        if (machine->king_select == 0x0eU) {
            if (width != 2U) {
                return false;
            }
            *value = *king_halfword(machine, machine->king_read_address);
            machine->king_read_address =
                next_king_address(machine->king_read_address);
            return true;
        }
        return width == 2U &&
               read_king_register(machine, address != PCFX_PORT_KING_DATA,
                                  value);
    default:
        return width == 2U && read_system_port(machine, address, value);
    }
}

static bool read_port(struct pcfx_machine *machine,
                      uint32_t address,
                      uint32_t width,
                      uint32_t *value)
{
    uint16_t half = 0U;
    if (machine->io_context == NULL) {
        return read_builtin_port(machine, address, width, value);
    }
    if (width == 1U) {
        uint8_t byte = 0U;
        if (machine->io_read8 == NULL ||
            !machine->io_read8(machine->io_context, address, &byte)) {
            return false;
        }
        *value = byte;
        return true;
    }
    if (machine->io_read16 == NULL ||
        !machine->io_read16(machine->io_context, address, &half)) {
        return false;
    }
    *value = half;
    return true;
}

/* A KING data write can be discarded only when it merely sets a value that
 * the video, sound, RAINBOW or DMA side would use later. The drive's registers
 * are handled apart; KRAM data, unknown numbers and values that enable an
 * interrupt or start playback or a transfer are refused. */
static bool king_write_is_inert(unsigned select, bool high, uint32_t value)
{
    switch (select) {
    case 0x08U: /* sub-channel start and interrupt, in either half */
        return (value & UINT32_C(3)) == 0U;
    case 0x09U: case 0x0aU: /* DMA address and size */
        return true;
    case 0x0bU: /* DMA start and interrupt enable */
        return high || (value & UINT32_C(3)) == 0U;
    case 0x0cU: case 0x0dU: /* KRAM read and write address */
    case 0x0fU: case 0x10U: /* page and background mode */
    case 0x12U: case 0x13U: case 0x14U: case 0x15U: case 0x16U:
    case 0x20U: case 0x21U: case 0x22U: case 0x23U:
    case 0x24U: case 0x25U: case 0x28U: case 0x29U:
    case 0x2aU: case 0x2bU: case 0x2cU: case 0x2dU:
    case 0x2eU: case 0x2fU: case 0x30U: case 0x31U:
    case 0x32U: case 0x33U: case 0x34U: case 0x35U:
    case 0x36U: case 0x37U: case 0x38U: case 0x39U:
    case 0x3aU: case 0x3bU: case 0x3cU: case 0x3dU:
    case 0x41U: case 0x42U: case 0x43U: case 0x44U:
    case 0x58U: case 0x59U: case 0x5aU:
    case 0x5cU: case 0x5dU: case 0x5eU: case 0x61U:
        return true;
    case 0x40U: /* RAINBOW transfer and raster interrupt enables */
    case 0x50U: /* ADPCM channel start */
        return high || (value & UINT32_C(3)) == 0U;
    case 0x51U: case 0x52U: /* ADPCM interrupt enables */
        return high || (value & UINT32_C(6)) == 0U;
    default:
        return false;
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
    case 0x12U: case 0x13U: /* probe */
        return true;
    case 0x05U: /* control: only the vertical blank interrupt enable */
        return (value & UINT32_C(0x07)) == 0U;
    case 0x0fU: /* DMA control: interrupt enables and repeat */
        return (value & UINT32_C(0x13)) == 0U;
    default:
        return false;
    }
}

/* A video controller data write at the low port, checked by the rule above.
 * The control and vertical timing registers are kept for the vertical blank
 * interrupt; a byte write replaces the low half. */
static bool write_vdc_register(struct pcfx_machine *machine,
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
        advance_display(machine, machine->clock);
        if (width == 1U) {
            value = (*kept & UINT32_C(0xff00)) | (value & UINT32_C(0xff));
        }
        *kept = (uint16_t)(select == 0x05U ? value & PCFX_VDC_BLANK_ENABLE
                                           : value & UINT32_C(0xffff));
    }
    return true;
}

/* Encoder register data. Only the picture mode changes anything the guest can
 * observe, from the next line on; the palette, priority, chroma key and blend
 * registers are only kept for the display. Undefined numbers are refused. */
static bool write_video_register(struct pcfx_machine *machine, uint32_t value)
{
    unsigned select = machine->video_select;
    if (select == 0U) {
        advance_display(machine, machine->clock);
        machine->video_raster.mode = (uint8_t)(value & UINT32_C(0x3));
        return true;
    }
    return select != 0x03U && select <= 0x15U;
}

/* Ports served while no device callbacks are attached, following the pinned
 * reference. Each latch is named; anything else is refused. */
static bool write_builtin_port(struct pcfx_machine *machine,
                               uint32_t address,
                               uint32_t width,
                               uint32_t value)
{
    /* Decoder settings; the decoder needs a transfer that stays refused. */
    if (span_fits(address, 2U, PCFX_PORT_RAINBOW, PCFX_PORT_RAINBOW_SIZE) &&
        (address & 1U) == 0U) {
        return true;
    }
    /* Sound registers; they change only what is heard. */
    if (span_fits(address, 2U, PCFX_PORT_PSG_BASE, PCFX_PORT_SOUND_SIZE) &&
        (address & 1U) == 0U) {
        return true;
    }
    switch (address) {
    case PCFX_PORT_PAD_CONTROL:
    case PCFX_PORT_PAD_CONTROL + 0x80U:
        write_pad_control(machine, address >> 7, value);
        return true;
    case PCFX_PORT_VCE_SELECT:
        machine->video_select = (uint8_t)(value & UINT32_C(0x1f));
        return true;
    case PCFX_PORT_VCE_DATA:
        return write_video_register(machine, value);
    case PCFX_PORT_BUS_RESET: /* Latch with no modeled reader. */
        return true;
    case PCFX_PORT_BACKUP_CONTROL:
        machine->backup_control = (uint8_t)(value & UINT32_C(0x3));
        return true;
    case PCFX_PORT_VDC_A:
    case PCFX_PORT_VDC_B:
        machine->vdc_select[address == PCFX_PORT_VDC_B] =
            (uint8_t)(value & UINT32_C(0x1f));
        return true;
    case PCFX_PORT_VDC_A + 4U:
    case PCFX_PORT_VDC_B + 4U:
        return write_vdc_register(machine,
                                  address == PCFX_PORT_VDC_B + 4U, width,
                                  value);
    case PCFX_PORT_KING_SELECT:
        machine->king_select = (uint8_t)(value & UINT32_C(0x7f));
        return true;
    case PCFX_PORT_KING_DATA:
    case PCFX_PORT_KING_DATA + 2U:
        if (machine->king_select <= 0x03U) {
            return write_drive_register(&machine->drive, machine->king_select,
                                        address != PCFX_PORT_KING_DATA, value);
        }
        if (machine->king_select == 0x0eU) { /* KING memory data */
            *king_halfword(machine, machine->king_write_address) =
                (uint16_t)value;
            machine->king_write_address =
                next_king_address(machine->king_write_address);
            return true;
        }
        keep_king_register(machine, address != PCFX_PORT_KING_DATA, value);
        return king_write_is_inert(machine->king_select,
                                   address != PCFX_PORT_KING_DATA, value);
    default:
        return width == 2U && write_system_port(machine, address, value);
    }
}

static bool write_port(struct pcfx_machine *machine,
                       uint32_t address,
                       uint32_t width,
                       uint32_t value)
{
    if (machine->io_context == NULL) {
        /* The port carries only the access width, as a device sees it. */
        uint32_t mask = width == 1U ? UINT32_C(0xff) : UINT32_C(0xffff);
        return write_builtin_port(machine, address, width, value & mask);
    }
    if (width == 1U) {
        return machine->io_write8 != NULL &&
               machine->io_write8(machine->io_context, address,
                                  (uint8_t)(value & UINT32_C(0xff)));
    }
    return machine->io_write16 != NULL &&
           machine->io_write16(machine->io_context, address,
                               (uint16_t)(value & UINT32_C(0xffff)));
}

static uint32_t sign_extend_16(uint16_t immediate)
{
    uint32_t value = (uint32_t)immediate;
    return (immediate & UINT16_C(0x8000)) != 0U
               ? value | UINT32_C(0xffff0000)
               : value;
}

static uint32_t sign_extend_26(uint32_t displacement)
{
    displacement &= UINT32_C(0x03ffffff);
    return (displacement & UINT32_C(0x02000000)) != 0U
               ? displacement | UINT32_C(0xfc000000)
               : displacement;
}

static uint32_t sign_extend_5(uint32_t immediate)
{
    immediate &= UINT32_C(0x1f);
    return (immediate & UINT32_C(0x10)) != 0U
               ? immediate | UINT32_C(0xffffffe0)
               : immediate;
}

static uint32_t sign_extend_9(uint32_t displacement)
{
    displacement &= UINT32_C(0x1ff);
    return (displacement & UINT32_C(0x100)) != 0U
               ? displacement | UINT32_C(0xfffffe00)
               : displacement;
}

static uint32_t read_register(const struct pcfx_machine *machine,
                              unsigned index)
{
    return index == 0U ? 0U : machine->gpr[index];
}

static void write_register(struct pcfx_machine *machine,
                           unsigned index,
                           uint32_t value)
{
    if (index != 0U) {
        machine->gpr[index] = value;
    }
}

/* Master clock ticks charged for one executed instruction. The counts are the
 * minimum counts of NEC U10082EJ1V0UM00 Table 5-11 (cache hit, no hazard, no
 * wait), so they are approximate lower bounds. */
static uint32_t instruction_cost(unsigned opcode, bool branch_taken)
{
    if (branch_taken) {
        return 3U;
    }
    switch (opcode) {
    case 0x08U: /* MUL */
    case 0x0aU: /* MULU */
        return 13U;
    case 0x09U: /* DIV */
        return 38U;
    case 0x0bU: /* DIVU */
        return 36U;
    case 0x19U: /* RETI */
        return 10U;
    case 0x06U: /* JMP */
    case 0x2aU: /* JR */
    case 0x2bU: /* JAL */
    case 0x30U: /* LD.B */
    case 0x31U: /* LD.H */
    case 0x33U: /* LD.W from the 32-bit bus */
    case 0x38U: /* IN.B */
    case 0x39U: /* IN.H */
        return 3U;
    case 0x3bU: /* IN.W */
        return 5U;
    default:
        return 1U;
    }
}

static enum pcfx_step_result stop_at(struct pcfx_machine *machine,
                                     enum pcfx_fault_cause cause,
                                     uint32_t pc,
                                     bool has_address,
                                     uint32_t address)
{
    if (!machine->stopped) {
        machine->stopped = true;
        machine->stop.cause = cause;
        if (cause != PCFX_FAULT_UNALIGNED_FETCH &&
            cause != PCFX_FAULT_UNMAPPED_FETCH) {
            machine->stop.opcode = (uint8_t)(machine->current_instruction >> 10);
        }
        machine->stop.pc = pc;
        machine->stop.has_address = has_address;
        machine->stop.address = address;
        if (cause == PCFX_FAULT_UNMAPPED_IO && machine->io_context == NULL &&
            (address == PCFX_PORT_KING_DATA ||
             address == PCFX_PORT_KING_DATA + 2U)) {
            machine->stop.has_king_register = true;
            machine->stop.king_register = machine->king_select;
        }
    }
    return PCFX_STEP_STOPPED;
}

static void set_add_flags(struct pcfx_machine *machine,
                          uint32_t left,
                          uint32_t right,
                          uint32_t result)
{
    machine->flag_cy = result < left;
    machine->flag_ov = ((~(left ^ right) & (left ^ result)) &
                        UINT32_C(0x80000000)) != 0U;
    machine->flag_sign = (result & UINT32_C(0x80000000)) != 0U;
    machine->flag_zero = result == 0U;
}

static void set_sub_flags(struct pcfx_machine *machine,
                          uint32_t left,
                          uint32_t right,
                          uint32_t result)
{
    machine->flag_cy = left < right;
    machine->flag_ov = (((left ^ right) & (left ^ result)) &
                        UINT32_C(0x80000000)) != 0U;
    machine->flag_sign = (result & UINT32_C(0x80000000)) != 0U;
    machine->flag_zero = result == 0U;
}

static void add_to_register(struct pcfx_machine *machine,
                            unsigned index,
                            uint32_t left,
                            uint32_t right)
{
    uint32_t result = left + right;
    write_register(machine, index, result);
    set_add_flags(machine, left, right, result);
}

/* Logical operations and shifts clear OV and set Z and S from the result. */
static void write_with_sz_flags(struct pcfx_machine *machine,
                                unsigned index,
                                uint32_t result)
{
    write_register(machine, index, result);
    machine->flag_ov = false;
    machine->flag_sign = (result & UINT32_C(0x80000000)) != 0U;
    machine->flag_zero = result == 0U;
}

/* Counts are 0..31. CY is the last bit shifted out, or clear for count 0. */
static void shift_left(struct pcfx_machine *machine,
                       unsigned index,
                       uint32_t value,
                       uint32_t count)
{
    count &= 31U;
    machine->flag_cy =
        count != 0U && ((value >> (32U - count)) & 1U) != 0U;
    write_with_sz_flags(machine, index, value << count);
}

static void shift_right(struct pcfx_machine *machine,
                        unsigned index,
                        uint32_t value,
                        uint32_t count,
                        bool arithmetic)
{
    uint32_t result;
    count &= 31U;
    machine->flag_cy =
        count != 0U && ((value >> (count - 1U)) & 1U) != 0U;
    result = value >> count;
    if (arithmetic && (value & UINT32_C(0x80000000)) != 0U) {
        result |= ~(UINT32_MAX >> count);
    }
    write_with_sz_flags(machine, index, result);
}

static int64_t signed_value(uint32_t value)
{
    return (value & UINT32_C(0x80000000)) != 0U
               ? (int64_t)value - INT64_C(0x100000000)
               : (int64_t)value;
}

/* r30 is written first, so reg2 == r30 keeps the low product. */
static void write_product(struct pcfx_machine *machine,
                          unsigned index,
                          uint64_t product,
                          bool is_signed)
{
    uint32_t low = (uint32_t)(product & UINT32_MAX);
    uint32_t high = (uint32_t)(product >> 32);
    uint32_t fits_high =
        is_signed && (low & UINT32_C(0x80000000)) != 0U ? UINT32_MAX : 0U;
    write_register(machine, 30U, high);
    write_with_sz_flags(machine, index, low);
    machine->flag_ov = high != fits_high;
}

/* The caller rejects a zero divisor. r30 is written first, so reg2 == r30
 * keeps the quotient. */
static void divide(struct pcfx_machine *machine,
                   unsigned index,
                   uint32_t dividend,
                   uint32_t divisor,
                   bool is_signed)
{
    uint32_t quotient;
    uint32_t remainder;
    bool overflow = false;
    if (is_signed) {
        /* Wide arithmetic keeps the most negative value by -1 defined. */
        int64_t left = signed_value(dividend);
        int64_t right = signed_value(divisor);
        quotient = (uint32_t)((uint64_t)(left / right) & UINT32_MAX);
        remainder = (uint32_t)((uint64_t)(left % right) & UINT32_MAX);
        overflow = dividend == UINT32_C(0x80000000) && divisor == UINT32_MAX;
    } else {
        quotient = dividend / divisor;
        remainder = dividend % divisor;
    }
    write_register(machine, 30U, remainder);
    write_with_sz_flags(machine, index, quotient);
    machine->flag_ov = overflow;
}

static bool branch_condition(const struct pcfx_machine *machine,
                             unsigned condition)
{
    switch (condition & 15U) {
    case 0U: return machine->flag_ov;
    case 1U: return machine->flag_cy;
    case 2U: return machine->flag_zero;
    case 3U: return machine->flag_cy || machine->flag_zero;
    case 4U: return machine->flag_sign;
    case 5U: return true;
    case 6U: return machine->flag_sign != machine->flag_ov;
    case 7U: return machine->flag_zero ||
                    machine->flag_sign != machine->flag_ov;
    case 8U: return !machine->flag_ov;
    case 9U: return !machine->flag_cy;
    case 10U: return !machine->flag_zero;
    case 11U: return !machine->flag_cy && !machine->flag_zero;
    case 12U: return !machine->flag_sign;
    case 13U: return false;
    case 14U: return machine->flag_sign == machine->flag_ov;
    case 15U: return !machine->flag_zero &&
                     machine->flag_sign == machine->flag_ov;
    }
    return false;
}

uint32_t pcfx_machine_read_system_register(const struct pcfx_machine *machine,
                                           unsigned index)
{
    uint32_t value;
    if (machine == NULL) {
        return 0U;
    }
    index &= 31U;
    value = machine->system_register[index];
    if (index == PCFX_SYSREG_PSW) {
        value |= (machine->flag_zero ? PCFX_PSW_ZERO : 0U) |
                 (machine->flag_sign ? PCFX_PSW_SIGN : 0U) |
                 (machine->flag_ov ? PCFX_PSW_OVERFLOW : 0U) |
                 (machine->flag_cy ? PCFX_PSW_CARRY : 0U);
    }
    return value;
}

static void write_psw(struct pcfx_machine *machine, uint32_t value)
{
    value &= PCFX_PSW_WRITABLE;
    machine->flag_zero = (value & PCFX_PSW_ZERO) != 0U;
    machine->flag_sign = (value & PCFX_PSW_SIGN) != 0U;
    machine->flag_ov = (value & PCFX_PSW_OVERFLOW) != 0U;
    machine->flag_cy = (value & PCFX_PSW_CARRY) != 0U;
    machine->system_register[PCFX_SYSREG_PSW] = value & ~PCFX_PSW_FLAGS;
}

/* Returns false, changing nothing, for a write Ovadrive cannot honor. */
static bool write_system_register(struct pcfx_machine *machine,
                                  unsigned index,
                                  uint32_t value)
{
    switch (index) {
    case PCFX_SYSREG_EIPC:
    case PCFX_SYSREG_FEPC:
    case PCFX_SYSREG_ADDTRE:
        machine->system_register[index] = value & UINT32_C(0xfffffffe);
        break;
    case PCFX_SYSREG_EIPSW:
    case PCFX_SYSREG_FEPSW:
        machine->system_register[index] = value & PCFX_PSW_WRITABLE;
        break;
    case PCFX_SYSREG_PSW:
        write_psw(machine, value);
        break;
    case PCFX_SYSREG_CHCW:
        /* No instruction cache is modeled, so its contents cannot move. */
        if ((value & PCFX_CACHE_COMMAND) == PCFX_CACHE_DUMP ||
            (value & PCFX_CACHE_COMMAND) == PCFX_CACHE_RESTORE) {
            return false;
        }
        machine->system_register[index] = value & PCFX_CACHE_STORED;
        break;
    default:
        /* Read-only and reserved registers ignore writes. */
        break;
    }
    return true;
}

bool pcfx_machine_reset(struct pcfx_machine *machine,
                        const uint8_t *rom,
                        size_t rom_size)
{
    if (machine == NULL || rom == NULL || rom_size != PCFX_ROM_SIZE) {
        return false;
    }
    memset(machine, 0, sizeof(*machine));
    machine->rom = rom;
    machine->rom_size = rom_size;
    machine->pc = PCFX_RESET_PC;
    machine->irq_mask = UINT16_C(0xffff);
    machine->system_register[PCFX_SYSREG_ECR] = UINT32_C(0x0000fff0);
    machine->system_register[PCFX_SYSREG_PSW] = UINT32_C(0x00008000);
    machine->system_register[PCFX_SYSREG_PIR] = UINT32_C(0x00008100);
    machine->system_register[PCFX_SYSREG_TKCW] = UINT32_C(0x000000e0);
    return true;
}

enum pcfx_step_result pcfx_machine_step(struct pcfx_machine *machine)
{
    uint32_t instruction_pc;
    uint32_t first_value;
    uint32_t second_value = 0U;
    uint16_t first;
    uint16_t second;
    unsigned opcode;
    unsigned reg1;
    unsigned reg2;
    uint32_t next_pc;
    bool extended;

    if (machine == NULL || machine->rom == NULL || machine->stopped) {
        return PCFX_STEP_STOPPED;
    }
    advance_timer(machine);
    advance_display(machine, machine->clock);
    advance_pads(machine);
    if (machine->halted && irq_accepted_level(machine) == 0U) {
        /* A guest nothing modeled can wake stops instead of spinning, so a
         * missing source shows. */
        uint64_t wake = irq_next_wake(machine);
        if (wake == UINT64_MAX) {
            /* HALT is a halfword, and the PC already follows it. */
            return stop_at(machine, PCFX_FAULT_HALT_WITHOUT_WAKE,
                           machine->pc - 2U, true, machine->pc - 2U);
        }
        machine->clock = wake;
        advance_timer(machine);
        advance_display(machine, machine->clock);
        advance_pads(machine);
    }
    {
        unsigned level = irq_accepted_level(machine);
        if (level != 0U) {
            enter_interrupt(machine, level);
            return PCFX_STEP_OK;
        }
    }
    instruction_pc = machine->pc;
    if ((instruction_pc & 1U) != 0U) {
        return stop_at(machine, PCFX_FAULT_UNALIGNED_FETCH, instruction_pc,
                       true, instruction_pc);
    }
    if (!read_bus(machine, instruction_pc, 2U, &first_value)) {
        return stop_at(machine, PCFX_FAULT_UNMAPPED_FETCH, instruction_pc,
                       true, instruction_pc);
    }
    first = (uint16_t)first_value;
    machine->current_instruction = first;
    opcode = (unsigned)(first >> 10);
    reg1 = (unsigned)(first & UINT16_C(0x001f));
    reg2 = (unsigned)((first >> 5) & UINT16_C(0x001f));
    extended = opcode >= 0x28U;
    if (extended) {
        if (instruction_pc > UINT32_MAX - 2U ||
            !span_is_mapped(machine, instruction_pc, 4U) ||
            !read_bus(machine, instruction_pc + 2U, 2U, &second_value)) {
            return stop_at(machine, PCFX_FAULT_UNMAPPED_FETCH,
                           instruction_pc, true, instruction_pc);
        }
        second = (uint16_t)second_value;
    } else {
        second = 0U;
    }

    next_pc = instruction_pc + (extended ? 4U : 2U);
    if ((first >> 13) == 4U) {
        unsigned condition = (unsigned)((first >> 9) & UINT16_C(0x000f));
        /* A signed 9-bit byte offset; bit 0 is ignored. */
        uint32_t displacement =
            sign_extend_9((uint32_t)(first & UINT16_C(0x01fe)));
        bool taken = branch_condition(machine, condition);
        if (taken) {
            next_pc = instruction_pc + displacement;
        }
        machine->clock += instruction_cost(opcode, taken);
        machine->pc = next_pc;
        machine->gpr[0] = 0U;
        return PCFX_STEP_OK;
    }
    switch (opcode) {
    case 0x00U: /* MOV */
        write_register(machine, reg2, read_register(machine, reg1));
        break;
    case 0x01U: /* ADD */
        add_to_register(machine, reg2, read_register(machine, reg2),
                        read_register(machine, reg1));
        break;
    case 0x02U: { /* SUB */
        uint32_t left = read_register(machine, reg2);
        uint32_t right = read_register(machine, reg1);
        write_register(machine, reg2, left - right);
        set_sub_flags(machine, left, right, left - right);
        break;
    }
    case 0x03U: { /* CMP */
        uint32_t left = read_register(machine, reg2);
        uint32_t right = read_register(machine, reg1);
        set_sub_flags(machine, left, right, left - right);
        break;
    }
    case 0x04U: /* SHL */
        shift_left(machine, reg2, read_register(machine, reg2),
                   read_register(machine, reg1));
        break;
    case 0x05U: /* SHR */
    case 0x07U: /* SAR */
        shift_right(machine, reg2, read_register(machine, reg2),
                    read_register(machine, reg1), opcode == 0x07U);
        break;
    case 0x06U:
        /* JMP [reg1]: the next fetch validates the target. */
        next_pc = read_register(machine, reg1) & UINT32_C(0xfffffffe);
        break;
    case 0x08U: { /* MUL */
        int64_t product = signed_value(read_register(machine, reg2)) *
                          signed_value(read_register(machine, reg1));
        write_product(machine, reg2, (uint64_t)product, true);
        break;
    }
    case 0x0aU: /* MULU */
        write_product(machine, reg2,
                      (uint64_t)read_register(machine, reg2) *
                          (uint64_t)read_register(machine, reg1),
                      false);
        break;
    case 0x09U: /* DIV */
    case 0x0bU: { /* DIVU */
        uint32_t divisor = read_register(machine, reg1);
        if (divisor == 0U) {
            return stop_at(machine, PCFX_FAULT_ZERO_DIVIDE, instruction_pc,
                           true, instruction_pc);
        }
        divide(machine, reg2, read_register(machine, reg2), divisor,
               opcode == 0x09U);
        break;
    }
    case 0x0cU: /* OR */
        write_with_sz_flags(machine, reg2,
                            read_register(machine, reg2) |
                                read_register(machine, reg1));
        break;
    case 0x0dU: /* AND */
        write_with_sz_flags(machine, reg2,
                            read_register(machine, reg2) &
                                read_register(machine, reg1));
        break;
    case 0x0eU: /* XOR */
        write_with_sz_flags(machine, reg2,
                            read_register(machine, reg2) ^
                                read_register(machine, reg1));
        break;
    case 0x0fU: /* NOT */
        write_with_sz_flags(machine, reg2, ~read_register(machine, reg1));
        break;
    case 0x10U: /* MOV imm5 */
        write_register(machine, reg2, sign_extend_5(reg1));
        break;
    case 0x11U: /* ADD imm5 */
        add_to_register(machine, reg2, read_register(machine, reg2),
                        sign_extend_5(reg1));
        break;
    case 0x12U: /* SETF */
        write_register(machine, reg2,
                       branch_condition(machine, reg1) ? 1U : 0U);
        break;
    case 0x13U: { /* CMP imm5 */
        uint32_t left = read_register(machine, reg2);
        uint32_t right = sign_extend_5(reg1);
        set_sub_flags(machine, left, right, left - right);
        break;
    }
    case 0x14U: /* SHL imm5 */
        shift_left(machine, reg2, read_register(machine, reg2), reg1);
        break;
    case 0x15U: /* SHR imm5 */
    case 0x17U: /* SAR imm5 */
        shift_right(machine, reg2, read_register(machine, reg2), reg1,
                    opcode == 0x17U);
        break;
    case 0x19U: { /* RETI */
        /* NP selects the pair saved for a nested (duplexed) exception. */
        bool nested = (machine->system_register[PCFX_SYSREG_PSW] &
                       PCFX_PSW_NP) != 0U;
        next_pc = machine->system_register[nested ? PCFX_SYSREG_FEPC
                                                  : PCFX_SYSREG_EIPC] &
                  UINT32_C(0xfffffffe);
        write_psw(machine,
                  machine->system_register[nested ? PCFX_SYSREG_FEPSW
                                                  : PCFX_SYSREG_EIPSW]);
        break;
    }
    case 0x1aU: /* HALT */
        machine->halted = true;
        break;
    case 0x1cU: /* LDSR reg2, sr */
        if (!write_system_register(machine, reg1,
                                   read_register(machine, reg2))) {
            return stop_at(machine, PCFX_FAULT_UNSUPPORTED_OPCODE,
                           instruction_pc, true, instruction_pc);
        }
        break;
    case 0x1dU: /* STSR sr, reg2 */
        write_register(machine, reg2,
                       pcfx_machine_read_system_register(machine, reg1));
        break;
    case 0x28U: /* MOVEA */
        write_register(machine, reg2,
                       read_register(machine, reg1) +
                           sign_extend_16(second));
        break;
    case 0x29U: /* ADDI */
        add_to_register(machine, reg2, read_register(machine, reg1),
                        sign_extend_16(second));
        break;
    case 0x2aU: { /* JR */
        uint32_t displacement =
            ((uint32_t)(first & UINT16_C(0x03ff)) << 16) |
            (uint32_t)second;
        displacement &= UINT32_C(0x03fffffe);
        next_pc = instruction_pc + sign_extend_26(displacement);
        break;
    }
    case 0x2bU: { /* JAL */
        uint32_t displacement =
            ((uint32_t)(first & UINT16_C(0x03ff)) << 16) |
            (uint32_t)second;
        displacement &= UINT32_C(0x03fffffe);
        write_register(machine, 31U, next_pc);
        next_pc = instruction_pc + sign_extend_26(displacement);
        break;
    }
    case 0x2cU: /* ORI */
        write_with_sz_flags(machine, reg2,
                            read_register(machine, reg1) | (uint32_t)second);
        break;
    case 0x2dU: /* ANDI */
        write_with_sz_flags(machine, reg2,
                            read_register(machine, reg1) & (uint32_t)second);
        break;
    case 0x2eU: /* XORI */
        write_with_sz_flags(machine, reg2,
                            read_register(machine, reg1) ^ (uint32_t)second);
        break;
    case 0x2fU: /* MOVHI */
        write_register(machine, reg2,
                       read_register(machine, reg1) +
                           ((uint32_t)second << 16));
        break;
    case 0x30U:   /* LD.B */
    case 0x31U:   /* LD.H */
    case 0x33U: { /* LD.W */
        uint32_t width = access_width(opcode);
        uint32_t address = (read_register(machine, reg1) +
                            sign_extend_16(second)) &
                           ~(width - 1U);
        uint32_t value = 0U;
        if (span_fits(address, width, PCFX_OPEN_BASE, PCFX_OPEN_SIZE) ||
            span_fits(address, width, PCFX_UNUSED_BASE, PCFX_UNUSED_SIZE)) {
            value = UINT32_MAX >> (32U - width * 8U);
        } else if (!read_backup(machine, address, width, &value) &&
                   !read_bus(machine, address, width, &value)) {
            return stop_at(machine, PCFX_FAULT_UNMAPPED_LOAD,
                           instruction_pc, true, address);
        }
        if (width == 1U && (value & UINT32_C(0x80)) != 0U) {
            value |= UINT32_C(0xffffff00);
        } else if (width == 2U) {
            value = sign_extend_16((uint16_t)value);
        }
        write_register(machine, reg2, value);
        /* Above the first 16 MiB the bus is 16 bits wide. */
        if (width == 4U && address >= UINT32_C(0x01000000)) {
            machine->clock += 2U;
        }
        break;
    }
    case 0x34U:   /* ST.B */
    case 0x35U:   /* ST.H */
    case 0x37U: { /* ST.W */
        uint32_t width = access_width(opcode);
        uint32_t address = (read_register(machine, reg1) +
                            sign_extend_16(second)) &
                           ~(width - 1U);
        if (!span_fits(address, width, PCFX_OPEN_BASE, PCFX_OPEN_SIZE) &&
            !span_fits(address, width, PCFX_IGNORED_BASE, PCFX_IGNORED_SIZE) &&
            !write_backup(machine, address, width,
                          read_register(machine, reg2)) &&
            !write_ram(machine, address, width,
                       read_register(machine, reg2))) {
            return stop_at(machine, PCFX_FAULT_UNMAPPED_STORE,
                           instruction_pc, true, address);
        }
        break;
    }
    case 0x38U:   /* IN.B */
    case 0x39U:   /* IN.H */
    case 0x3bU: { /* IN.W */
        uint32_t width = access_width(opcode);
        uint32_t port = (read_register(machine, reg1) +
                         sign_extend_16(second)) &
                        ~(width - 1U);
        uint32_t value = 0U;
        uint32_t high = 0U;
        if (!read_port(machine, port, width == 1U ? 1U : 2U, &value)) {
            return stop_at(machine, PCFX_FAULT_UNMAPPED_IO, instruction_pc,
                           true, port);
        }
        if (width == 4U) {
            if (!read_port(machine, port | 2U, 2U, &high)) {
                return stop_at(machine, PCFX_FAULT_UNMAPPED_IO,
                               instruction_pc, true, port | 2U);
            }
            value |= high << 16;
        }
        write_register(machine, reg2, value);
        break;
    }
    case 0x3cU:   /* OUT.B */
    case 0x3dU:   /* OUT.H */
    case 0x3fU: { /* OUT.W */
        uint32_t width = access_width(opcode);
        uint32_t port = (read_register(machine, reg1) +
                         sign_extend_16(second)) &
                        ~(width - 1U);
        uint32_t value = read_register(machine, reg2);
        if (!write_port(machine, port, width == 1U ? 1U : 2U, value)) {
            return stop_at(machine, PCFX_FAULT_UNMAPPED_IO, instruction_pc,
                           true, port);
        }
        /* A refused high half leaves the low half in the device. */
        if (width == 4U &&
            !write_port(machine, port | 2U, 2U, value >> 16)) {
            return stop_at(machine, PCFX_FAULT_UNMAPPED_IO, instruction_pc,
                           true, port | 2U);
        }
        break;
    }
    default:
        return stop_at(machine, PCFX_FAULT_UNSUPPORTED_OPCODE,
                       instruction_pc, true, instruction_pc);
    }
    machine->clock += instruction_cost(opcode, false);
    machine->pc = next_pc;
    machine->gpr[0] = 0U;
    return PCFX_STEP_OK;
}

bool pcfx_machine_read_ram_word(const struct pcfx_machine *machine,
                                uint32_t address,
                                uint32_t *value)
{
    return machine != NULL && value != NULL &&
           span_fits(address, 4U, PCFX_RAM_BASE, PCFX_RAM_SIZE) &&
           read_bus(machine, address, 4U, value);
}

static bool rom_write_halfword(uint8_t *rom,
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

static uint16_t encode_register_instruction(unsigned opcode,
                                            unsigned source,
                                            unsigned destination)
{
    return (uint16_t)((uint16_t)(opcode << 10) |
                      (uint16_t)((destination & 31U) << 5) |
                      (uint16_t)(source & 31U));
}

static bool rom_emit_instruction(uint8_t *rom,
                                 uint32_t *pc,
                                 uint16_t first,
                                 uint16_t second)
{
    uint32_t current;
    if (pc == NULL || *pc > UINT32_MAX - 3U) {
        return false;
    }
    current = *pc;
    if (!rom_write_halfword(rom, current, first) ||
        !rom_write_halfword(rom, current + 2U, second)) {
        return false;
    }
    *pc = current + 4U;
    return true;
}

static bool rom_emit_short(uint8_t *rom, uint32_t *pc, uint16_t instruction)
{
    uint32_t current;
    if (pc == NULL || *pc > UINT32_MAX - 1U) {
        return false;
    }
    current = *pc;
    if (!rom_write_halfword(rom, current, instruction)) {
        return false;
    }
    *pc = current + 2U;
    return true;
}

static bool rom_emit_movea(uint8_t *rom,
                           uint32_t *pc,
                           unsigned base,
                           unsigned destination,
                           uint16_t immediate)
{
    return rom_emit_instruction(
        rom, pc, encode_register_instruction(0x28U, base, destination),
        immediate);
}

static bool rom_emit_io(uint8_t *rom,
                        uint32_t *pc,
                        bool output,
                        unsigned reg,
                        uint16_t port)
{
    return rom_emit_instruction(
        rom, pc, encode_register_instruction(output ? 0x3dU : 0x39U,
                                             0U, reg),
        port);
}

static bool rom_emit_branch(uint8_t *rom,
                            uint32_t *pc,
                            unsigned condition,
                            uint32_t target)
{
    uint32_t displacement;
    uint16_t instruction;
    if (pc == NULL) {
        return false;
    }
    displacement = target - *pc;
    if ((displacement & 1U) != 0U ||
        (displacement > UINT32_C(254) &&
         displacement < UINT32_MAX - UINT32_C(255))) {
        return false;
    }
    instruction = (uint16_t)(UINT16_C(0x8000) |
                             (uint16_t)((condition & 15U) << 9) |
                             (uint16_t)(displacement & 0x01feU));
    return rom_emit_short(rom, pc, instruction);
}

static bool rom_emit_jr(uint8_t *rom,
                        uint32_t *pc,
                        uint32_t displacement)
{
    uint16_t first = (uint16_t)(UINT16_C(0xa800) |
                                (uint16_t)((displacement >> 16) &
                                           UINT32_C(0x03ff)));
    uint16_t second = (uint16_t)(displacement & UINT32_C(0x0000ffff));
    return rom_emit_instruction(rom, pc, first, second);
}

static bool rom_emit_king_select(uint8_t *rom,
                                 uint32_t *pc,
                                 unsigned register_index,
                                 unsigned value_register)
{
    return rom_emit_movea(rom, pc, 0U, value_register,
                          (uint16_t)register_index) &&
           rom_emit_io(rom, pc, true, value_register,
                       (uint16_t)PCFX_PORT_KING_SELECT);
}

static bool rom_emit_king_data_write(uint8_t *rom,
                                     uint32_t *pc,
                                     unsigned value_register)
{
    return rom_emit_io(rom, pc, true, value_register,
                       (uint16_t)PCFX_PORT_KING_DATA);
}

static bool build_diagnostic_rom(struct pcfx_diagnostic *diagnostic)
{
    static const uint8_t read_command[6] = {
        UINT8_C(0x08), UINT8_C(0x00), UINT8_C(0x00),
        UINT8_C(0x01), UINT8_C(0x01), UINT8_C(0x00)
    };
    uint8_t command[6];
    uint32_t pc = PCFX_DIAG_ROM_CODE;
    uint32_t data_loop;
    uint32_t scan_loop;
    uint32_t status_poll;
    uint32_t sum_good;
    unsigned index;
    if (diagnostic == NULL || diagnostic->rom == NULL) {
        return false;
    }
    /* The reset vector jumps to the in-tree authored program at 0xfff01000. */
    {
        uint32_t reset_pc = PCFX_DIAG_ROM_ENTRY;
        if (!rom_emit_jr(diagnostic->rom, &reset_pc,
                         PCFX_DIAG_ROM_CODE - PCFX_DIAG_ROM_ENTRY)) {
            return false;
        }
    }
    memcpy(command, read_command, sizeof(command));
    if (diagnostic->guest == PCFX_DIAG_GUEST_BAD_COMMAND) {
        command[0] = UINT8_C(0xff);
    }

    if (!rom_emit_movea(diagnostic->rom, &pc, 0U, 8U,
                        (uint16_t)(PCFX_KING_ACK | PCFX_KING_SELECT)) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 9U, PCFX_KING_SELECT) ||
        !rom_emit_king_select(diagnostic->rom, &pc, 1U, 6U) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 7U,
                        UINT16_C(0x0084)) ||
        !rom_emit_king_data_write(diagnostic->rom, &pc, 7U)) {
        return false;
    }
    for (index = 0U; index < 6U; ++index) {
        if (!rom_emit_king_select(diagnostic->rom, &pc, 0U, 6U) ||
            !rom_emit_movea(diagnostic->rom, &pc, 0U, 10U,
                            command[index]) ||
            !rom_emit_king_data_write(diagnostic->rom, &pc, 10U) ||
            !rom_emit_king_select(diagnostic->rom, &pc, 1U, 6U) ||
            !rom_emit_king_data_write(diagnostic->rom, &pc, 8U) ||
            !rom_emit_king_data_write(diagnostic->rom, &pc, 9U)) {
            return false;
        }
    }
    for (index = 0U; index < PCFX_DIAG_FIRST_DATA_DELAY; ++index) {
        if (!rom_emit_short(diagnostic->rom, &pc,
                            encode_register_instruction(0x01U, 0U, 0U))) {
            return false;
        }
    }
    if (!rom_emit_movea(diagnostic->rom, &pc, 0U, 2U,
                        (uint16_t)PCFX_DIAG_SECTOR_SIZE) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 3U, UINT16_C(0)) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 6U, UINT16_C(0))) {
        return false;
    }
    data_loop = pc;
    if (!rom_emit_king_select(diagnostic->rom, &pc, 0U, 6U) ||
        !rom_emit_io(diagnostic->rom, &pc, false, 10U,
                     (uint16_t)PCFX_PORT_KING_DATA) ||
        !rom_emit_king_select(diagnostic->rom, &pc, 1U, 6U) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 7U,
                        (uint16_t)(PCFX_KING_ACK | PCFX_KING_SELECT)) ||
        !rom_emit_king_data_write(diagnostic->rom, &pc, 7U) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 7U,
                        (uint16_t)PCFX_KING_SELECT) ||
        !rom_emit_king_data_write(diagnostic->rom, &pc, 7U) ||
        !rom_emit_short(diagnostic->rom, &pc,
                        encode_register_instruction(0x01U, 10U, 3U)) ||
        !rom_emit_short(diagnostic->rom, &pc,
                        (uint16_t)((0x11U << 10) | (2U << 5) | 31U)) ||
        !rom_emit_short(diagnostic->rom, &pc,
                        encode_register_instruction(0x03U, 0U, 2U)) ||
        !rom_emit_branch(diagnostic->rom, &pc, 10U, data_loop)) {
        return false;
    }

    /* KING register 2's mode edge acknowledges the phase-mismatch IRQ. */
    if (!rom_emit_king_select(diagnostic->rom, &pc, 2U, 6U) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 7U, UINT16_C(2)) ||
        !rom_emit_king_data_write(diagnostic->rom, &pc, 7U) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 7U, UINT16_C(0)) ||
        !rom_emit_king_data_write(diagnostic->rom, &pc, 7U) ||
        !rom_emit_king_select(diagnostic->rom, &pc, 0U, 6U) ||
        !rom_emit_io(diagnostic->rom, &pc, false, 10U,
                     (uint16_t)PCFX_PORT_KING_DATA) ||
        !rom_emit_king_select(diagnostic->rom, &pc, 1U, 6U) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 7U,
                        (uint16_t)(PCFX_KING_ACK | PCFX_KING_SELECT)) ||
        !rom_emit_king_data_write(diagnostic->rom, &pc, 7U) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 7U,
                        (uint16_t)PCFX_KING_SELECT) ||
        !rom_emit_king_data_write(diagnostic->rom, &pc, 7U) ||
        !rom_emit_king_select(diagnostic->rom, &pc, 0U, 6U) ||
        !rom_emit_io(diagnostic->rom, &pc, false, 10U,
                     (uint16_t)PCFX_PORT_KING_DATA) ||
        !rom_emit_king_select(diagnostic->rom, &pc, 1U, 6U) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 7U,
                        (uint16_t)(PCFX_KING_ACK | PCFX_KING_SELECT)) ||
        !rom_emit_king_data_write(diagnostic->rom, &pc, 7U) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 7U,
                        (uint16_t)PCFX_KING_SELECT) ||
        !rom_emit_king_data_write(diagnostic->rom, &pc, 7U)) {
        return false;
    }
    if (!rom_emit_movea(diagnostic->rom, &pc, 0U, 14U,
                        UINT16_C(0x011d)) ||
        !rom_emit_short(diagnostic->rom, &pc,
                        encode_register_instruction(0x03U, 14U, 3U))) {
        return false;
    }
    {
        sum_good = pc + 10U;
        if (!rom_emit_branch(diagnostic->rom, &pc, 2U, sum_good) ||
            !rom_emit_movea(diagnostic->rom, &pc, 0U, 15U, UINT16_C(1)) ||
            !rom_emit_jr(diagnostic->rom, &pc, UINT32_C(8)) ||
            !rom_emit_movea(diagnostic->rom, &pc, 0U, 15U, UINT16_C(0))) {
            return false;
        }
    }

    if (!rom_emit_instruction(diagnostic->rom, &pc,
                              encode_register_instruction(0x2fU, 0U, 16U),
                              UINT16_C(0x5046)) ||
        !rom_emit_movea(diagnostic->rom, &pc, 16U, 16U,
                        UINT16_C(0x5821)) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 1U,
                        UINT16_C(0x4000)) ||
        !rom_emit_instruction(diagnostic->rom, &pc,
                              encode_register_instruction(0x37U, 1U, 16U),
                              UINT16_C(0x4000))) {
        return false;
    }

    /* Enable the VCE backdrop. Its neutral-chroma palette is written per scan. */
    if (!rom_emit_movea(diagnostic->rom, &pc, 0U, 6U, UINT16_C(0)) ||
        !rom_emit_io(diagnostic->rom, &pc, true, 6U,
                     (uint16_t)PCFX_PORT_VCE_SELECT) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 7U, UINT16_C(0x0100)) ||
        !rom_emit_io(diagnostic->rom, &pc, true, 7U,
                     (uint16_t)PCFX_PORT_VCE_DATA) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 6U, UINT16_C(1)) ||
        !rom_emit_io(diagnostic->rom, &pc, true, 6U,
                     (uint16_t)PCFX_PORT_VCE_SELECT) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 7U, UINT16_C(0)) ||
        !rom_emit_io(diagnostic->rom, &pc, true, 7U,
                     (uint16_t)PCFX_PORT_VCE_DATA)) {
        return false;
    }
    scan_loop = pc;
    if (!rom_emit_movea(diagnostic->rom, &pc, 0U, 6U,
                        PCFX_PAD_INPUT_CONTROL) ||
        !rom_emit_io(diagnostic->rom, &pc, true, 6U,
                     (uint16_t)PCFX_PORT_PAD_CONTROL)) {
        return false;
    }
    status_poll = pc;
    if (!rom_emit_io(diagnostic->rom, &pc, false, 13U,
                     (uint16_t)PCFX_PORT_PAD_CONTROL) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 14U,
                        UINT16_C(0x000e)) ||
        !rom_emit_short(diagnostic->rom, &pc,
                        encode_register_instruction(0x03U, 14U, 13U)) ||
        !rom_emit_branch(diagnostic->rom, &pc, 10U, status_poll) ||
        !rom_emit_io(diagnostic->rom, &pc, false, 11U,
                     (uint16_t)PCFX_PORT_PAD_LOW) ||
        !rom_emit_io(diagnostic->rom, &pc, false, 12U,
                     (uint16_t)PCFX_PORT_PAD_HIGH) ||
        !rom_emit_short(diagnostic->rom, &pc,
                        encode_register_instruction(0x01U, 15U, 11U)) ||
        !rom_emit_movea(diagnostic->rom, &pc, 11U, 12U, UINT16_C(0)) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 14U,
                        PCFX_VCE_NEUTRAL_CHROMA)) {
        return false;
    }
    for (index = 0U; index < 8U; ++index) {
        if (!rom_emit_short(diagnostic->rom, &pc,
                            encode_register_instruction(0x01U, 11U, 11U))) {
            return false;
        }
    }
    if (!rom_emit_short(diagnostic->rom, &pc,
                        encode_register_instruction(0x01U, 14U, 11U)) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 6U, UINT16_C(1)) ||
        !rom_emit_io(diagnostic->rom, &pc, true, 6U,
                     (uint16_t)PCFX_PORT_VCE_SELECT) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 7U, UINT16_C(0)) ||
        !rom_emit_io(diagnostic->rom, &pc, true, 7U,
                     (uint16_t)PCFX_PORT_VCE_DATA) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 6U, UINT16_C(2)) ||
        !rom_emit_io(diagnostic->rom, &pc, true, 6U,
                     (uint16_t)PCFX_PORT_VCE_SELECT) ||
        !rom_emit_io(diagnostic->rom, &pc, true, 11U,
                     (uint16_t)PCFX_PORT_VCE_DATA) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 6U, UINT16_C(0)) ||
        !rom_emit_io(diagnostic->rom, &pc, true, 6U,
                     (uint16_t)PCFX_PORT_PSG_BASE) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 7U,
                        UINT16_C(0x00ff)) ||
        !rom_emit_io(diagnostic->rom, &pc, true, 7U,
                     (uint16_t)(PCFX_PORT_PSG_BASE + 2U)) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 7U,
                        PCFX_PSG_FREQUENCY_BASE) ||
        !rom_emit_short(diagnostic->rom, &pc,
                        encode_register_instruction(0x01U, 12U, 7U)) ||
        !rom_emit_io(diagnostic->rom, &pc, true, 7U,
                     (uint16_t)(PCFX_PORT_PSG_BASE + 4U)) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 7U, UINT16_C(0)) ||
        !rom_emit_io(diagnostic->rom, &pc, true, 7U,
                     (uint16_t)(PCFX_PORT_PSG_BASE + 6U)) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 7U,
                        UINT16_C(0x001f)) ||
        !rom_emit_io(diagnostic->rom, &pc, true, 7U,
                     (uint16_t)(PCFX_PORT_PSG_BASE + 8U)) ||
        !rom_emit_movea(diagnostic->rom, &pc, 0U, 7U,
                        UINT16_C(0x00ff)) ||
        !rom_emit_io(diagnostic->rom, &pc, true, 7U,
                     (uint16_t)(PCFX_PORT_PSG_BASE + 10U))) {
        return false;
    }
    for (index = 0U; index < 32U; ++index) {
        uint16_t wave_value = index < 16U ? UINT16_C(0)
                                          : UINT16_C(0x001f);
        if (!rom_emit_movea(diagnostic->rom, &pc, 0U, 11U, wave_value) ||
            !rom_emit_io(diagnostic->rom, &pc, true, 11U,
                         (uint16_t)(PCFX_PORT_PSG_BASE + 12U))) {
            return false;
        }
    }
    if (!rom_emit_movea(diagnostic->rom, &pc, 0U, 7U,
                        UINT16_C(0x009f)) ||
        !rom_emit_io(diagnostic->rom, &pc, true, 7U,
                     (uint16_t)(PCFX_PORT_PSG_BASE + 8U)) ||
        !rom_emit_jr(diagnostic->rom, &pc, scan_loop - pc)) {
        return false;
    }
    return true;
}

static void diagnostic_set_phase(struct pcfx_diagnostic *diagnostic,
                                enum pcfx_diag_phase phase)
{
    if (diagnostic->phase == phase) {
        return;
    }
    diagnostic->phase = phase;
    if (diagnostic->phase_order_count < 6U) {
        diagnostic->phase_order[diagnostic->phase_order_count] = phase;
        ++diagnostic->phase_order_count;
    }
}

static void diagnostic_set_req(struct pcfx_diagnostic *diagnostic, bool value)
{
    if (value && !diagnostic->req) {
        ++diagnostic->request_assertions;
    }
    diagnostic->req = value;
}

static void diagnostic_set_irq(struct pcfx_diagnostic *diagnostic, bool value)
{
    if (diagnostic->irq_asserted == value) {
        return;
    }
    diagnostic->irq_asserted = value;
    if (value) {
        ++diagnostic->irq_assertions;
    }
}

static bool diagnostic_io_fail(struct pcfx_diagnostic *diagnostic,
                               enum pcfx_diag_fault fault)
{
    ++diagnostic->invalid_handshakes;
    diagnostic->diagnostic_fault = fault;
    diagnostic_set_req(diagnostic, false);
    diagnostic_set_phase(diagnostic, PCFX_DIAG_PHASE_FAULT);
    return false;
}

static bool diagnostic_read_scsi_data(struct pcfx_diagnostic *diagnostic,
                                      uint16_t *value)
{
    if (!diagnostic->req || diagnostic->ack || diagnostic->read_pending) {
        return diagnostic_io_fail(diagnostic, PCFX_DIAG_FAULT_ILLEGAL_IO);
    }
    switch (diagnostic->phase) {
    case PCFX_DIAG_PHASE_DATA_IN: {
        size_t offset = (size_t)PCFX_DIAG_SECTOR_SIZE +
                        (size_t)diagnostic->acknowledged_sector_bytes;
        if (diagnostic->acknowledged_sector_bytes >=
                PCFX_DIAG_SECTOR_SIZE ||
            offset >= sizeof(diagnostic->track)) {
            return diagnostic_io_fail(diagnostic,
                                      PCFX_DIAG_FAULT_ILLEGAL_IO);
        }
        diagnostic->pending_bus_byte = diagnostic->track[offset];
        *value = (uint16_t)diagnostic->pending_bus_byte;
        diagnostic->read_pending = true;
        ++diagnostic->guest_sector_bytes;
        return true;
    }
    case PCFX_DIAG_PHASE_STATUS:
        diagnostic->pending_bus_byte = diagnostic->completion_status;
        *value = (uint16_t)diagnostic->pending_bus_byte;
        diagnostic->read_pending = true;
        return true;
    case PCFX_DIAG_PHASE_MESSAGE:
        diagnostic->pending_bus_byte = diagnostic->completion_message;
        *value = (uint16_t)diagnostic->pending_bus_byte;
        diagnostic->read_pending = true;
        return true;
    default:
        return diagnostic_io_fail(diagnostic, PCFX_DIAG_FAULT_ILLEGAL_IO);
    }
}

static bool diagnostic_valid_read6(const struct pcfx_diagnostic *diagnostic)
{
    return diagnostic->track_loaded && diagnostic->command_byte_count == 6U &&
           diagnostic->command_bytes[0] == UINT8_C(0x08) &&
           diagnostic->command_bytes[1] == UINT8_C(0x00) &&
           diagnostic->command_bytes[2] == UINT8_C(0x00) &&
           diagnostic->command_bytes[3] == UINT8_C(0x01) &&
           diagnostic->command_bytes[4] == UINT8_C(0x01) &&
           diagnostic->command_bytes[5] == UINT8_C(0x00);
}

static void diagnostic_enter_status(struct pcfx_diagnostic *diagnostic,
                                    uint8_t status)
{
    diagnostic->completion_status = status;
    diagnostic_set_phase(diagnostic, PCFX_DIAG_PHASE_STATUS);
    diagnostic_set_req(diagnostic, true);
    diagnostic_set_irq(diagnostic, true);
    diagnostic->irq_asserted_for_status = diagnostic->irq_asserted;
}

static bool diagnostic_finish_acknowledge(struct pcfx_diagnostic *diagnostic)
{
    if (!diagnostic->ack || !diagnostic->ack_pending) {
        return diagnostic_io_fail(diagnostic, PCFX_DIAG_FAULT_ILLEGAL_IO);
    }
    diagnostic->ack = false;
    diagnostic->ack_pending = false;
    ++diagnostic->acknowledge_falls;
    switch (diagnostic->phase) {
    case PCFX_DIAG_PHASE_COMMAND:
        if (!diagnostic->command_write_pending ||
            diagnostic->command_byte_count >= 6U) {
            return diagnostic_io_fail(diagnostic,
                                      PCFX_DIAG_FAULT_ILLEGAL_IO);
        }
        diagnostic->command_bytes[diagnostic->command_byte_count] =
            diagnostic->king_data;
        ++diagnostic->command_byte_count;
        diagnostic->command_write_pending = false;
        if (diagnostic->command_byte_count == 6U) {
            if (!diagnostic_valid_read6(diagnostic)) {
                diagnostic_enter_status(diagnostic, UINT8_C(0x02));
            } else {
                diagnostic->command_accepted_guest_work =
                    diagnostic->guest_work + UINT64_C(1);
                diagnostic->data_delay_remaining =
                    PCFX_DIAG_FIRST_DATA_DELAY;
                diagnostic_set_req(diagnostic, false);
            }
        } else {
            diagnostic_set_req(diagnostic, true);
        }
        return true;
    case PCFX_DIAG_PHASE_DATA_IN:
        if (!diagnostic->read_pending) {
            return diagnostic_io_fail(diagnostic,
                                      PCFX_DIAG_FAULT_ILLEGAL_IO);
        }
        diagnostic->read_pending = false;
        ++diagnostic->acknowledged_sector_bytes;
        if (diagnostic->acknowledged_sector_bytes ==
            PCFX_DIAG_SECTOR_SIZE) {
            diagnostic_enter_status(diagnostic, UINT8_C(0x00));
        } else {
            diagnostic_set_req(diagnostic, true);
        }
        return true;
    case PCFX_DIAG_PHASE_STATUS:
        if (!diagnostic->read_pending) {
            return diagnostic_io_fail(diagnostic,
                                      PCFX_DIAG_FAULT_ILLEGAL_IO);
        }
        diagnostic->read_pending = false;
        diagnostic_set_phase(diagnostic, PCFX_DIAG_PHASE_MESSAGE);
        diagnostic_set_req(diagnostic, true);
        return true;
    case PCFX_DIAG_PHASE_MESSAGE:
        if (!diagnostic->read_pending) {
            return diagnostic_io_fail(diagnostic,
                                      PCFX_DIAG_FAULT_ILLEGAL_IO);
        }
        diagnostic->read_pending = false;
        diagnostic_set_req(diagnostic, false);
        diagnostic_set_phase(diagnostic, PCFX_DIAG_PHASE_COMPLETE);
        return true;
    default:
        return diagnostic_io_fail(diagnostic, PCFX_DIAG_FAULT_ILLEGAL_IO);
    }
}

static uint16_t diagnostic_scsi_bus_status(
    const struct pcfx_diagnostic *diagnostic)
{
    uint16_t value = diagnostic->king_selected & UINT8_C(0x7f);
    if (diagnostic->req) {
        value |= UINT16_C(0x0008);
    }
    if (diagnostic->phase == PCFX_DIAG_PHASE_STATUS ||
        diagnostic->phase == PCFX_DIAG_PHASE_MESSAGE) {
        value |= UINT16_C(0x0040);
    }
    if (diagnostic->phase == PCFX_DIAG_PHASE_COMMAND ||
        diagnostic->phase == PCFX_DIAG_PHASE_STATUS) {
        value |= UINT16_C(0x0020);
    }
    if (diagnostic->phase == PCFX_DIAG_PHASE_MESSAGE) {
        value |= UINT16_C(0x0010);
    }
    if (diagnostic->irq_asserted) {
        value |= UINT16_C(0x8000);
    }
    return value;
}

static bool diagnostic_read_king(struct pcfx_diagnostic *diagnostic,
                                 uint32_t address,
                                 uint16_t *value)
{
    if (address == PCFX_PORT_KING_SELECT) {
        *value = (uint16_t)(diagnostic->king_selected & UINT8_C(0x7f));
        if (diagnostic->irq_asserted) {
            *value |= UINT16_C(0x8000);
        }
        return true;
    }
    if (address != PCFX_PORT_KING_DATA) {
        diagnostic->diagnostic_fault = PCFX_DIAG_FAULT_UNSUPPORTED_IO;
        return false;
    }
    switch (diagnostic->king_selected) {
    case PCFX_KING_SCSI_DATA:
        return diagnostic_read_scsi_data(diagnostic, value);
    case PCFX_KING_SCSI_INITIATE:
        *value = diagnostic->king_control;
        return true;
    case PCFX_KING_SCSI_MODE:
        *value = diagnostic->king_mode;
        return true;
    case PCFX_KING_SCSI_STATUS:
        *value = diagnostic_scsi_bus_status(diagnostic);
        return true;
    default:
        *value = 0U;
        return true;
    }
}

static bool diagnostic_write_king_initiate(
    struct pcfx_diagnostic *diagnostic,
    uint8_t value)
{
    bool select = (value & PCFX_KING_SELECT) != 0U;
    bool ack = (value & PCFX_KING_ACK) != 0U;
    bool old_select = (diagnostic->king_control & PCFX_KING_SELECT) != 0U;
    bool old_ack = diagnostic->ack;
    if (select && !old_select && diagnostic->phase == PCFX_DIAG_PHASE_IDLE) {
        diagnostic_set_phase(diagnostic, PCFX_DIAG_PHASE_COMMAND);
        diagnostic_set_req(diagnostic, true);
    }
    if (ack && !old_ack) {
        bool bus_has_data = diagnostic->phase == PCFX_DIAG_PHASE_COMMAND
                                ? diagnostic->command_write_pending
                                : diagnostic->read_pending;
        if (!diagnostic->req || !bus_has_data) {
            return diagnostic_io_fail(diagnostic,
                                      PCFX_DIAG_FAULT_ILLEGAL_IO);
        }
        diagnostic->ack = true;
        diagnostic->ack_pending = true;
        diagnostic_set_req(diagnostic, false);
        ++diagnostic->acknowledge_rises;
    } else if (!ack && old_ack) {
        if (!diagnostic_finish_acknowledge(diagnostic)) {
            return false;
        }
    } else if (ack && old_ack) {
        return diagnostic_io_fail(diagnostic, PCFX_DIAG_FAULT_ILLEGAL_IO);
    }
    diagnostic->king_control = value;
    return true;
}

static bool diagnostic_write_king(struct pcfx_diagnostic *diagnostic,
                                  uint32_t address,
                                  uint16_t value)
{
    uint8_t low = (uint8_t)(value & UINT16_C(0x00ff));
    if (address == PCFX_PORT_KING_SELECT) {
        diagnostic->king_selected = low & UINT8_C(0x7f);
        return true;
    }
    if (address != PCFX_PORT_KING_DATA) {
        diagnostic->diagnostic_fault = PCFX_DIAG_FAULT_UNSUPPORTED_IO;
        return false;
    }
    switch (diagnostic->king_selected) {
    case PCFX_KING_SCSI_DATA:
        if (diagnostic->phase != PCFX_DIAG_PHASE_COMMAND ||
            !diagnostic->req || diagnostic->ack ||
            diagnostic->command_write_pending) {
            return diagnostic_io_fail(diagnostic,
                                      PCFX_DIAG_FAULT_ILLEGAL_IO);
        }
        diagnostic->king_data = low;
        diagnostic->command_write_pending = true;
        return true;
    case PCFX_KING_SCSI_INITIATE:
        return diagnostic_write_king_initiate(diagnostic, low);
    case PCFX_KING_SCSI_MODE:
        if ((diagnostic->king_mode & UINT8_C(0x02)) != 0U &&
            (low & UINT8_C(0x02)) == 0U && diagnostic->irq_asserted) {
            diagnostic_set_irq(diagnostic, false);
            ++diagnostic->irq_acknowledgements;
            diagnostic->irq_cleared_by_register_ack = true;
        }
        diagnostic->king_mode = low;
        return true;
    default:
        diagnostic->diagnostic_fault = PCFX_DIAG_FAULT_UNSUPPORTED_IO;
        return false;
    }
}

static bool diagnostic_read_pad(struct pcfx_diagnostic *diagnostic,
                                uint32_t address,
                                uint16_t *value)
{
    if (address == PCFX_PORT_PAD_CONTROL) {
        uint16_t status = diagnostic->pad_control & UINT16_C(0x0007);
        if (diagnostic->pad_complete) {
            status |= PCFX_PAD_KOEND;
            diagnostic->pad_complete = false;
            diagnostic->pad_status_acknowledged = true;
            ++diagnostic->pad_status_acknowledgements;
        }
        *value = status;
        return true;
    }
    if (!diagnostic->pad_status_acknowledged) {
        return diagnostic_io_fail(diagnostic, PCFX_DIAG_FAULT_ILLEGAL_IO);
    }
    if (address == PCFX_PORT_PAD_LOW) {
        if (diagnostic->pad_read_low) {
            return diagnostic_io_fail(diagnostic,
                                      PCFX_DIAG_FAULT_ILLEGAL_IO);
        }
        *value = diagnostic->pad_latched_low;
        diagnostic->pad_read_low = true;
    } else if (address == PCFX_PORT_PAD_HIGH) {
        if (diagnostic->pad_read_high) {
            return diagnostic_io_fail(diagnostic,
                                      PCFX_DIAG_FAULT_ILLEGAL_IO);
        }
        *value = diagnostic->pad_latched_high;
        diagnostic->pad_read_high = true;
    } else {
        diagnostic->diagnostic_fault = PCFX_DIAG_FAULT_UNSUPPORTED_IO;
        return false;
    }
    if (diagnostic->pad_read_low && diagnostic->pad_read_high) {
        uint32_t index = diagnostic->pad_scans;
        if (index < 3U) {
            diagnostic->pad_low[index] = diagnostic->pad_latched_low;
            diagnostic->pad_high[index] = diagnostic->pad_latched_high;
        }
        if (diagnostic->pad_scans != UINT32_MAX) {
            ++diagnostic->pad_scans;
        }
        diagnostic->pad_read_low = false;
        diagnostic->pad_read_high = false;
    }
    return true;
}

static bool diagnostic_write_pad(struct pcfx_diagnostic *diagnostic,
                                 uint32_t address,
                                 uint16_t value)
{
    if (address != PCFX_PORT_PAD_CONTROL) {
        diagnostic->diagnostic_fault = PCFX_DIAG_FAULT_UNSUPPORTED_IO;
        return false;
    }
    if ((value & UINT16_C(0x0001)) != 0U &&
        (diagnostic->pad_control & UINT16_C(0x0001)) == 0U) {
        if ((value & UINT16_C(0x0004)) == 0U ||
            diagnostic->pad_scanning || diagnostic->pad_complete ||
            (diagnostic->pad_scans > 0U &&
             !diagnostic->pad_status_acknowledged)) {
            return diagnostic_io_fail(diagnostic,
                                      PCFX_DIAG_FAULT_ILLEGAL_IO);
        }
        diagnostic->pad_latched_low = (uint16_t)(diagnostic->pad_live &
                                                  UINT32_C(0xffff));
        diagnostic->pad_latched_high = (uint16_t)(UINT16_C(0xf000) |
                                                   ((diagnostic->pad_live >>
                                                     16) &
                                                    UINT32_C(0x0fff)));
        diagnostic->pad_status_acknowledged = false;
        diagnostic->pad_read_low = false;
        diagnostic->pad_read_high = false;
        diagnostic->pad_scanning = true;
        diagnostic->pad_work_remaining = PCFX_DIAG_PAD_SCAN_DELAY;
    }
    diagnostic->pad_control = value & UINT16_C(0x0007);
    return true;
}

static void diagnostic_write_vce(struct pcfx_diagnostic *diagnostic,
                                 uint16_t value)
{
    uint16_t offset = diagnostic->vce_palette_offset & UINT16_C(0x01ff);
    switch (diagnostic->vce_select & UINT16_C(0x001f)) {
    case 0U:
        diagnostic->vce_picture_mode = value;
        break;
    case 1U:
        diagnostic->vce_palette_offset = value & UINT16_C(0x01ff);
        break;
    case 2U:
        diagnostic->vce_palette[offset] = value;
        diagnostic->palette_entry_zero = diagnostic->vce_palette[0];
        diagnostic->vce_palette_offset =
            (uint16_t)((offset + 1U) & UINT16_C(0x01ff));
        if (diagnostic->pad_scans > 0U) {
            diagnostic->last_video_scan = diagnostic->pad_scans;
        }
        break;
    default:
        break;
    }
}

static void diagnostic_write_psg(struct pcfx_diagnostic *diagnostic,
                                 uint32_t address,
                                 uint8_t value)
{
    uint8_t reg = (uint8_t)((address - PCFX_PORT_PSG_BASE) / 2U);
    if (reg < sizeof(diagnostic->psg_register)) {
        diagnostic->psg_register[reg] = value;
    }
    switch (reg) {
    case 0U:
        diagnostic->psg_select = value & UINT8_C(0x07);
        break;
    case 1U:
        diagnostic->psg_master_balance = value;
        break;
    case 2U:
        diagnostic->psg_frequency =
            (uint16_t)((diagnostic->psg_frequency & UINT16_C(0x0f00)) |
                       value);
        break;
    case 3U:
        diagnostic->psg_frequency =
            (uint16_t)((diagnostic->psg_frequency & UINT16_C(0x00ff)) |
                       ((uint16_t)(value & UINT8_C(0x0f)) << 8));
        break;
    case 4U:
        diagnostic->psg_control = value;
        if ((value & UINT8_C(0x80)) != 0U &&
            diagnostic->pad_scans > 0U) {
            diagnostic->last_audio_scan = diagnostic->pad_scans;
        }
        break;
    case 5U:
        diagnostic->psg_channel_balance = value;
        break;
    case 6U:
        if ((diagnostic->psg_control & UINT8_C(0x40)) != 0U) {
            diagnostic->psg_register[6] = value & UINT8_C(0x1f);
        } else {
            uint8_t wave_index = diagnostic->psg_wave_index & UINT8_C(0x1f);
            diagnostic->psg_waveform[wave_index] = value & UINT8_C(0x1f);
            if (wave_index == 0U) {
                diagnostic->psg_waveform_first_sample =
                    value & UINT8_C(0x1f);
            }
            diagnostic->psg_wave_index =
                (uint8_t)((wave_index + 1U) & UINT8_C(0x1f));
        }
        break;
    default:
        break;
    }
}

static bool diagnostic_io_read(void *context,
                               uint32_t address,
                               uint16_t *value)
{
    struct pcfx_diagnostic *diagnostic =
        (struct pcfx_diagnostic *)context;
    if (diagnostic == NULL || value == NULL) {
        return false;
    }
    if (address >= PCFX_PORT_KING_SELECT &&
        address <= PCFX_PORT_KING_DATA) {
        return diagnostic_read_king(diagnostic, address, value);
    }
    if (address == PCFX_PORT_PAD_CONTROL || address == PCFX_PORT_PAD_LOW ||
        address == PCFX_PORT_PAD_HIGH) {
        return diagnostic_read_pad(diagnostic, address, value);
    }
    if (address == PCFX_PORT_VCE_SELECT) {
        *value = diagnostic->vce_select;
        return true;
    }
    if (address == PCFX_PORT_VCE_DATA) {
        *value = diagnostic->vce_select == 2U
                     ? diagnostic->vce_palette[
                           diagnostic->vce_palette_offset & UINT16_C(0x01ff)]
                     : 0U;
        return true;
    }
    if (address >= PCFX_PORT_PSG_BASE &&
        address <= PCFX_PORT_PSG_BASE + 18U &&
        ((address - PCFX_PORT_PSG_BASE) & 1U) == 0U) {
        *value = diagnostic->psg_register[
            (address - PCFX_PORT_PSG_BASE) / 2U];
        return true;
    }
    diagnostic->diagnostic_fault = PCFX_DIAG_FAULT_UNSUPPORTED_IO;
    return false;
}

static bool diagnostic_io_write(void *context,
                                uint32_t address,
                                uint16_t value)
{
    struct pcfx_diagnostic *diagnostic =
        (struct pcfx_diagnostic *)context;
    if (diagnostic == NULL) {
        return false;
    }
    if (address >= PCFX_PORT_KING_SELECT &&
        address <= PCFX_PORT_KING_DATA) {
        return diagnostic_write_king(diagnostic, address, value);
    }
    if (address == PCFX_PORT_PAD_CONTROL) {
        return diagnostic_write_pad(diagnostic, address, value);
    }
    if (address == PCFX_PORT_VCE_SELECT) {
        diagnostic->vce_select = value & UINT16_C(0x001f);
        return true;
    }
    if (address == PCFX_PORT_VCE_DATA) {
        diagnostic_write_vce(diagnostic, value);
        return true;
    }
    if (address >= PCFX_PORT_PSG_BASE &&
        address <= PCFX_PORT_PSG_BASE + 18U &&
        ((address - PCFX_PORT_PSG_BASE) & 1U) == 0U) {
        diagnostic_write_psg(diagnostic, address,
                             (uint8_t)(value & UINT16_C(0x00ff)));
        return true;
    }
    diagnostic->diagnostic_fault = PCFX_DIAG_FAULT_UNSUPPORTED_IO;
    return false;
}

static void diagnostic_tick(struct pcfx_diagnostic *diagnostic)
{
    if (diagnostic->data_delay_remaining > 0U &&
        diagnostic->guest_work > diagnostic->command_accepted_guest_work) {
        --diagnostic->data_delay_remaining;
        if (diagnostic->data_delay_remaining == 0U) {
            diagnostic_set_phase(diagnostic, PCFX_DIAG_PHASE_DATA_IN);
            diagnostic_set_req(diagnostic, true);
            diagnostic->first_data_guest_work = diagnostic->guest_work;
            diagnostic->irq_clear_during_data = !diagnostic->irq_asserted;
        }
    }
    if (diagnostic->pad_scanning && diagnostic->pad_work_remaining > 0U) {
        --diagnostic->pad_work_remaining;
        if (diagnostic->pad_work_remaining == 0U) {
            diagnostic->pad_scanning = false;
            diagnostic->pad_complete = true;
            diagnostic->pad_control &= UINT16_C(0x0006);
        }
    }
}

static void diagnostic_render(struct pcfx_diagnostic *diagnostic)
{
    size_t index;
    uint16_t color = 0U;
    uint32_t pixel;
    bool audio_enabled =
        (diagnostic->psg_control & UINT8_C(0x80)) != 0U;
    uint32_t volume = diagnostic->psg_control & UINT8_C(0x1f);
    if ((diagnostic->vce_picture_mode & UINT16_C(0x7f00)) != 0U) {
        color = diagnostic->palette_entry_zero;
    }
    pixel = UINT32_C(0xff000000);
    if ((color & UINT16_C(0x00ff)) == PCFX_VCE_NEUTRAL_CHROMA) {
        uint32_t luma = (uint32_t)(color >> 8);
        pixel |= (luma << 16) | (luma << 8) | luma;
    }
    for (index = 0U; index <
                      PCFX_DIAG_FRAME_WIDTH * PCFX_DIAG_FRAME_HEIGHT;
         ++index) {
        diagnostic->frame[index] = pixel;
    }
    for (index = 0U; index < PCFX_DIAG_PCM_FRAMES; ++index) {
        int32_t sample = 0;
        if (audio_enabled) {
            uint8_t wave_index =
                (uint8_t)((diagnostic->psg_phase >> 11) & 31U);
            uint8_t wave_sample =
                diagnostic->psg_waveform[wave_index] & UINT8_C(0x1f);
            sample = ((int32_t)wave_sample - 16) * (int32_t)volume * 512 /
                     31;
        }
        diagnostic->pcm[index * 2U] = (int16_t)sample;
        diagnostic->pcm[index * 2U + 1U] = (int16_t)sample;
        if (audio_enabled) {
            diagnostic->psg_phase += diagnostic->psg_frequency;
        }
    }
}

static const uint8_t diagnostic_track_magic[8] = {
    UINT8_C(0x4f), UINT8_C(0x56), UINT8_C(0x41), UINT8_C(0x44),
    UINT8_C(0x52), UINT8_C(0x49), UINT8_C(0x56), UINT8_C(0x45)
};

struct pcfx_diagnostic *pcfx_diagnostic_create(enum pcfx_diag_guest guest)
{
    struct pcfx_diagnostic *diagnostic;
    if (guest != PCFX_DIAG_GUEST_READ6 &&
        guest != PCFX_DIAG_GUEST_BAD_COMMAND) {
        return NULL;
    }
    diagnostic = (struct pcfx_diagnostic *)calloc(1U, sizeof(*diagnostic));
    if (diagnostic == NULL) {
        return NULL;
    }
    diagnostic->rom = (uint8_t *)calloc(PCFX_ROM_SIZE, 1U);
    if (diagnostic->rom == NULL) {
        free(diagnostic);
        return NULL;
    }
    diagnostic->guest = guest;
    if (!build_diagnostic_rom(diagnostic)) {
        free(diagnostic->rom);
        free(diagnostic);
        return NULL;
    }
    return diagnostic;
}

void pcfx_diagnostic_destroy(struct pcfx_diagnostic *diagnostic)
{
    if (diagnostic != NULL) {
        free(diagnostic->rom);
        free(diagnostic);
    }
}

bool pcfx_diagnostic_reset(struct pcfx_diagnostic *diagnostic)
{
    uint8_t saved_track[PCFX_DIAG_TRACK_SIZE];
    uint8_t *rom;
    enum pcfx_diag_guest guest;
    if (diagnostic == NULL || diagnostic->rom == NULL ||
        !diagnostic->track_loaded) {
        return false;
    }
    rom = diagnostic->rom;
    guest = diagnostic->guest;
    memcpy(saved_track, diagnostic->track, sizeof(saved_track));
    memset(diagnostic, 0, sizeof(*diagnostic));
    diagnostic->rom = rom;
    diagnostic->guest = guest;
    diagnostic->track_loaded = true;
    memcpy(diagnostic->track, saved_track, sizeof(saved_track));
    if (!pcfx_machine_reset(&diagnostic->machine, diagnostic->rom,
                            PCFX_ROM_SIZE)) {
        return false;
    }
    diagnostic->machine.io_read16 = diagnostic_io_read;
    diagnostic->machine.io_write16 = diagnostic_io_write;
    diagnostic->machine.io_context = diagnostic;
    diagnostic->phase = PCFX_DIAG_PHASE_IDLE;
    diagnostic->phase_order[0] = PCFX_DIAG_PHASE_IDLE;
    diagnostic->phase_order_count = 1U;
    diagnostic->pad_control = UINT16_C(0x0006);
    diagnostic_render(diagnostic);
    return true;
}

bool pcfx_diagnostic_load_track(struct pcfx_diagnostic *diagnostic,
                                const uint8_t *bytes,
                                size_t size)
{
    if (diagnostic == NULL || bytes == NULL ||
        size != PCFX_DIAG_TRACK_SIZE ||
        memcmp(bytes, diagnostic_track_magic,
               sizeof(diagnostic_track_magic)) != 0) {
        return false;
    }
    memcpy(diagnostic->track, bytes, PCFX_DIAG_TRACK_SIZE);
    diagnostic->track_loaded = true;
    return pcfx_diagnostic_reset(diagnostic);
}

enum pcfx_diag_state pcfx_diagnostic_advance(
    struct pcfx_diagnostic *diagnostic,
    uint32_t pad_mask,
    uint32_t instruction_budget)
{
    uint32_t attempted = 0U;
    uint32_t target_scan;
    uint32_t marker = 0U;
    bool marker_was_set;
    if (diagnostic == NULL || !diagnostic->track_loaded ||
        diagnostic->machine.rom == NULL) {
        return PCFX_DIAG_NOT_READY;
    }
    if (diagnostic->machine.stopped) {
        return PCFX_DIAG_GUEST_STOPPED;
    }
    if (instruction_budget == 0U) {
        return PCFX_DIAG_BUDGET_EXHAUSTED;
    }
    diagnostic->pad_live = pad_mask;
    marker_was_set = pcfx_machine_read_ram_word(
                         &diagnostic->machine, PCFX_DIAG_MARKER_ADDRESS,
                         &marker) && marker == PCFX_DIAG_MARKER;
    target_scan = diagnostic->pad_scans == UINT32_MAX
                      ? UINT32_MAX
                      : diagnostic->pad_scans + 1U;
    while (attempted < instruction_budget) {
        if (pcfx_machine_step(&diagnostic->machine) != PCFX_STEP_OK) {
            if (diagnostic->phase != PCFX_DIAG_PHASE_FAULT) {
                diagnostic_set_phase(diagnostic, PCFX_DIAG_PHASE_FAULT);
            }
            diagnostic_render(diagnostic);
            return PCFX_DIAG_GUEST_STOPPED;
        }
        ++attempted;
        ++diagnostic->guest_work;
        diagnostic_tick(diagnostic);
        marker = 0U;
        if (pcfx_machine_read_ram_word(&diagnostic->machine,
                                       PCFX_DIAG_MARKER_ADDRESS, &marker) &&
            marker == PCFX_DIAG_MARKER) {
            if (!marker_was_set ||
                (diagnostic->pad_scans >= target_scan &&
                 diagnostic->last_video_scan >= target_scan &&
                 diagnostic->last_audio_scan >= target_scan)) {
                diagnostic_render(diagnostic);
                return PCFX_DIAG_GUEST_COMPLETE;
            }
        }
    }
    diagnostic_render(diagnostic);
    return PCFX_DIAG_BUDGET_EXHAUSTED;
}

bool pcfx_diagnostic_snapshot(const struct pcfx_diagnostic *diagnostic,
                             struct pcfx_diag_snapshot *snapshot)
{
    uint32_t marker = 0U;
    size_t index;
    if (diagnostic == NULL || snapshot == NULL) {
        return false;
    }
    memset(snapshot, 0, sizeof(*snapshot));
    snapshot->phase = diagnostic->phase;
    snapshot->fault = diagnostic->machine.stop.cause;
    snapshot->diagnostic_fault = diagnostic->diagnostic_fault;
    snapshot->pc = diagnostic->machine.pc;
    snapshot->has_fault_address = diagnostic->machine.stop.has_address;
    snapshot->fault_address = diagnostic->machine.stop.address;
    snapshot->instruction_word = diagnostic->machine.current_instruction;
    snapshot->stopped = diagnostic->machine.stopped;
    snapshot->guest_work = diagnostic->guest_work;
    snapshot->guest_sector_bytes = diagnostic->guest_sector_bytes;
    snapshot->acknowledged_sector_bytes =
        diagnostic->acknowledged_sector_bytes;
    snapshot->guest_sector_sum = diagnostic->machine.gpr[3];
    if (pcfx_machine_read_ram_word(&diagnostic->machine,
                                   PCFX_DIAG_MARKER_ADDRESS, &marker) &&
        marker == PCFX_DIAG_MARKER) {
        snapshot->guest_completion_marker = marker;
    }
    for (index = 0U; index < 6U; ++index) {
        snapshot->command_bytes[index] =
            index < diagnostic->command_byte_count
                ? diagnostic->command_bytes[index]
                : 0U;
    }
    snapshot->command_byte_count = diagnostic->command_byte_count;
    snapshot->command_accepted_guest_work =
        diagnostic->command_accepted_guest_work;
    snapshot->first_data_guest_work = diagnostic->first_data_guest_work;
    snapshot->completion_status = diagnostic->completion_status;
    snapshot->completion_message = diagnostic->completion_message;
    snapshot->data_delay_remaining = diagnostic->data_delay_remaining;
    snapshot->req = diagnostic->req;
    snapshot->irq_asserted = diagnostic->irq_asserted;
    snapshot->irq_assertions = diagnostic->irq_assertions;
    snapshot->irq_acknowledgements = diagnostic->irq_acknowledgements;
    snapshot->irq_clear_during_data = diagnostic->irq_clear_during_data;
    snapshot->irq_asserted_for_status =
        diagnostic->irq_asserted_for_status;
    snapshot->irq_cleared_by_register_ack =
        diagnostic->irq_cleared_by_register_ack;
    snapshot->request_assertions = diagnostic->request_assertions;
    snapshot->acknowledge_rises = diagnostic->acknowledge_rises;
    snapshot->acknowledge_falls = diagnostic->acknowledge_falls;
    snapshot->invalid_handshakes = diagnostic->invalid_handshakes;
    snapshot->phase_order_count = diagnostic->phase_order_count;
    for (index = 0U; index < 6U; ++index) {
        snapshot->phase_order[index] = diagnostic->phase_order[index];
    }
    snapshot->pad_scans = diagnostic->pad_scans;
    memcpy(snapshot->pad_low, diagnostic->pad_low, sizeof(snapshot->pad_low));
    memcpy(snapshot->pad_high, diagnostic->pad_high,
           sizeof(snapshot->pad_high));
    snapshot->pad_status_acknowledgements =
        diagnostic->pad_status_acknowledgements;
    snapshot->palette_entry_zero = diagnostic->palette_entry_zero;
    snapshot->psg_frequency = diagnostic->psg_frequency;
    snapshot->psg_control = diagnostic->psg_control;
    snapshot->psg_waveform_first_sample =
        diagnostic->psg_waveform_first_sample;
    snapshot->xrgb8888 = diagnostic->frame;
    snapshot->pixel_count = PCFX_DIAG_FRAME_WIDTH * PCFX_DIAG_FRAME_HEIGHT;
    snapshot->frame_width = PCFX_DIAG_FRAME_WIDTH;
    snapshot->frame_height = PCFX_DIAG_FRAME_HEIGHT;
    snapshot->pcm_stereo = diagnostic->pcm;
    snapshot->pcm_frames = PCFX_DIAG_PCM_FRAMES;
    snapshot->pcm_rate = PCFX_DIAG_PCM_RATE;
    return true;
}
