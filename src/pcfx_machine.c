#include "pcfx_machine.h"
#include "pcfx_ports.h"
#include "pcfx_adpcm.h"
#include "pcfx_video.h"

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
#define PCFX_PORT_RAINBOW UINT32_C(0x0200)
#define PCFX_PORT_RAINBOW_SIZE UINT32_C(0x0018)
#define PCFX_PORT_VDC_A UINT32_C(0x0400)
#define PCFX_PORT_VDC_B UINT32_C(0x0500)
#define PCFX_PORT_BUS_RESET UINT32_C(0x0700)
/* A word no device answers, which the stock boot reads. */
#define PCFX_PORT_UNUSED_WORD UINT32_C(0x007ffff0)
/* A halfword in the memory mirror of the ports that no device answers, which
 * the stock boot also reads. */
#define PCFX_MIRRORED_UNUSED_HALFWORD UINT32_C(0x807fffc0)
#define PCFX_PORT_BACKUP_CONTROL UINT32_C(0x0c80)
#define PCFX_PORT_SOUND_SIZE UINT32_C(0x0040)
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
#define PCFX_IRQ_KING UINT16_C(0x0004)
/* KING status bits 10 and 11: ADPCM and raster line interrupts pending. */
#define PCFX_KING_ADPCM_STATUS UINT32_C(0x0400)
/* KING status bit 14: the drive's interrupt. */
#define PCFX_KING_DRIVE_STATUS UINT32_C(0x4000)
#define PCFX_KING_RASTER_STATUS UINT32_C(0x0800)
#define PCFX_IRQ_PAD UINT16_C(0x0010)
/* Master clock ticks from starting a pad scan to its latch. */
#define PCFX_PAD_SCAN_CLOCKS UINT32_C(1536)
#define PCFX_PAD_SCAN_START UINT32_C(0x01)
#define PCFX_PAD_SCAN_DONE UINT32_C(0x0008)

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
    case 0x12U:
        *mask = UINT32_C(0xffff);
        return &machine->king_bg0.priority;
    case 0x13U:
        *mask = UINT32_C(0x0f);
        return &machine->king_bg0.microprogram_address;
    case 0x15U:
        *mask = UINT32_C(1);
        return &machine->king_program_control;
    case 0x16U:
        *mask = UINT32_C(0x0f);
        return &machine->king_bg0.scroll_mode;
    case 0x20U:
        *mask = UINT32_C(0xff);
        return &machine->king_bg0.bat_base;
    case 0x21U:
        *mask = UINT32_C(0xff);
        return &machine->king_bg0.cg_base;
    case 0x22U:
        *mask = UINT32_C(0xff);
        return &machine->king_bg0.sub_bat_base;
    case 0x23U:
        *mask = UINT32_C(0xff);
        return &machine->king_bg0.sub_cg_base;
    case 0x2cU:
        *mask = UINT32_C(0xffff);
        return &machine->king_bg0.size;
    case 0x30U:
        *mask = UINT32_C(0x7ff);
        return &machine->king_bg0.x_scroll;
    case 0x31U:
        *mask = UINT32_C(0x7ff);
        return &machine->king_bg0.y_scroll;
    default:
        return NULL;
    }
}

/* A KING data read of a kept register. The page setting and microprogram
 * control read their low half from either port. Register 0x0B is the transfer
 * interrupt flag, clear since starting a transfer stops the guest. Register
 * 0x53 is the sound playback status, and other numbers above 0x10 with no
 * readable register have nothing to report. */
static bool read_king_register(struct pcfx_machine *machine,
                               bool high,
                               uint32_t *value)
{
    uint32_t mask;
    const uint32_t *kept = king_kept_register(machine, &mask);
    if (machine->king_select == 0x53U) { /* either half reads and clears */
        *value = pcfx_adpcm_read_status(&machine->adpcm, machine->clock);
        return true;
    }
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

#define PCFX_DRIVE_TRANSFER_MODE UINT8_C(0x02)
/* Line bits I/O, C/D and MSG of each phase, at bit 2 and up. */
static uint8_t drive_phase_lines(enum pcfx_drive_phase phase)
{
    static const uint8_t lines[] = {
        0x00U,                 /* bus free */
        0x40U | 0x08U,         /* command: BSY, C/D */
        0x40U | 0x04U,         /* data in: BSY, I/O */
        0x40U | 0x0cU,         /* status: BSY, C/D, I/O */
        0x40U | 0x10U | 0x0cU  /* message in: BSY, MSG, C/D, I/O */
    };
    return lines[phase];
}

static bool drive_phase_expected(const struct pcfx_drive *drive)
{
    return ((drive_phase_lines(drive->phase) >> 2) & 7U) ==
           drive->expected_phase;
}

/* Raises REQ. In transfer mode a request outside the expected phase raises the
 * drive's interrupt. */
static void drive_request(struct pcfx_drive *drive)
{
    drive->req = true;
    if ((drive->mode & PCFX_DRIVE_TRANSFER_MODE) != 0U &&
        !drive_phase_expected(drive)) {
        drive->interrupt = true;
    }
}

static void drive_report_status(struct pcfx_drive *drive, uint8_t status)
{
    drive->phase = PCFX_DRIVE_STATUS;
    drive->data = status;
    drive_request(drive);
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
    case 0x1eU: /* prevent or allow removal: refused by the drive itself */
        drive->sense_key = 0x05U;  /* illegal request */
        drive->sense_code = 0x27U;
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
        drive_request(drive);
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
            drive_request(drive);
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
        drive_request(drive);
        break;
    case PCFX_DRIVE_DATA_IN:
        if (drive->reply_position >= PCFX_DRIVE_SENSE_SIZE) {
            drive_report_status(drive, 0U); /* good */
        } else {
            drive->data = drive->reply[drive->reply_position++];
            drive_request(drive);
        }
        break;
    case PCFX_DRIVE_STATUS:
        drive->phase = PCFX_DRIVE_MESSAGE_IN;
        drive->data = 0U; /* command complete */
        drive_request(drive);
        break;
    case PCFX_DRIVE_MESSAGE_IN:
        drive->phase = PCFX_DRIVE_BUS_FREE;
        break;
    case PCFX_DRIVE_BUS_FREE:
        break;
    }
    return true;
}

/* A receive takes each data-in byte as it is requested. */
static void drive_receive(struct pcfx_drive *drive)
{
    if (drive->receiving && drive->phase == PCFX_DRIVE_DATA_IN && drive->req &&
        !drive->byte_ready &&
        (drive->control & PCFX_DRIVE_ACK) == 0U) {
        drive->byte_ready = true;
        drive->received = drive->data;
    }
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
    if (select == 7U) { /* receive start, from either half */
        if (!reset_held &&
            (drive->mode & PCFX_DRIVE_TRANSFER_MODE) != 0U) {
            drive->receiving = true;
            drive_receive(drive);
        }
        return true;
    }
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
                drive->receiving = false;
                drive->byte_ready = false;
                drive->interrupt = false;
                drive->received = 0U;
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
        /* Leaving transfer mode drops the receive and the interrupt. */
        if ((drive->mode & PCFX_DRIVE_TRANSFER_MODE) != 0U &&
            (value & PCFX_DRIVE_TRANSFER_MODE) == 0U) {
            drive->receiving = false;
            drive->byte_ready = false;
            drive->interrupt = false;
            drive->control &= (uint8_t)~PCFX_DRIVE_ACK;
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
    uint32_t lines = drive_phase_lines(drive->phase);
    if ((drive->control & PCFX_DRIVE_SEL) != 0U) {
        lines |= 0x02U;
    }
    if (drive->req) {
        lines |= 0x20U;
    }
    return lines | (uint32_t)(drive->control & PCFX_DRIVE_RST);
}

/* A read of the received byte at the high half of register 0x05. While
 * receiving it takes the byte: an ACK pulse moves the drive on. With no byte
 * ready it would acknowledge something the receive never saw, which is not
 * modeled. */
static bool take_drive_byte(struct pcfx_drive *drive, uint32_t *value)
{
    if ((drive->control & PCFX_DRIVE_RST) != 0U) {
        *value = 0U;
        return true;
    }
    *value = drive->received;
    if (!drive->receiving) {
        return true;
    }
    if (!drive->byte_ready) {
        return false;
    }
    drive->byte_ready = false;
    drive->control |= PCFX_DRIVE_ACK;
    if (!drive_advance(drive)) {
        return false;
    }
    drive->control &= (uint8_t)~PCFX_DRIVE_ACK;
    if (!drive_advance(drive)) {
        return false;
    }
    drive_receive(drive);
    return true;
}

/* A KING data read of the drive's registers 0x00 to 0x07. */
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
        /* ACK, whether I/O, C/D and MSG are as expected, the interrupt and
         * a received byte that is ready. */
        if (high || (drive->control & PCFX_DRIVE_RST) != 0U) {
            return 0U;
        }
        status = (drive->control & PCFX_DRIVE_ACK) != 0U ? 0x01U : 0U;
        if (drive_phase_expected(drive)) {
            status |= 0x08U;
        }
        if (drive->interrupt) {
            status |= 0x10U;
        }
        if (drive->byte_ready) {
            status |= 0x40U;
        }
        return status;
    case 0x07U: /* interrupt acknowledge */
        return UINT32_C(0xff);
    default: /* 0x06, the received data byte */
        return drive->received;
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
static const uint16_t irq_sources[5] = {PCFX_IRQ_TIMER, PCFX_IRQ_PAD,
                                        PCFX_IRQ_VDC_A, PCFX_IRQ_VDC_B,
                                        PCFX_IRQ_KING};

static uint16_t irq_pending(const struct pcfx_machine *machine)
{
    uint16_t pending = 0U;
    if ((machine->timer_control & PCFX_TIMER_REQUEST) != 0U) {
        pending |= PCFX_IRQ_TIMER;
    }
    if (machine->pad_scan[0].latched || machine->pad_scan[1].latched) {
        pending |= PCFX_IRQ_PAD;
    }
    if (pcfx_video_interrupt(machine, 0U)) {
        pending |= PCFX_IRQ_VDC_A;
    }
    if (pcfx_video_interrupt(machine, 1U)) {
        pending |= PCFX_IRQ_VDC_B;
    }
    if (machine->king_raster_pending || machine->adpcm.pending ||
        machine->drive.interrupt) {
        pending |= PCFX_IRQ_KING;
    }
    return pending;
}

/* A source's level, 8 to 15, from its three priority bits: the timer's and the
 * pads' in the second priority register, the video controllers' and the KING's
 * in the first. */
static unsigned irq_level(const struct pcfx_machine *machine, uint16_t source)
{
    unsigned priority =
        source == PCFX_IRQ_TIMER
            ? (unsigned)machine->irq_priority[1] >> 6
        : source == PCFX_IRQ_PAD
            ? (unsigned)machine->irq_priority[1]
            : (unsigned)machine->irq_priority[0] >>
                  (source == PCFX_IRQ_VDC_A  ? 9U
                   : source == PCFX_IRQ_KING ? 6U
                                             : 3U);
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
    for (size_t index = 0U; index < 5U; ++index) {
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
        if (irq_source_accepted(machine, chip == 0U ? PCFX_IRQ_VDC_A
                                                    : PCFX_IRQ_VDC_B)) {
            uint64_t blank = pcfx_video_next_event(machine, chip);
            if (blank < wake) {
                wake = blank;
            }
        }
    }
    if (irq_source_accepted(machine, PCFX_IRQ_KING)) {
        uint64_t line = pcfx_video_next_raster_line(machine);
        uint64_t sound = pcfx_adpcm_next_event(&machine->adpcm);
        if (line < wake) {
            wake = line;
        }
        if (sound < wake) {
            wake = sound;
        }
    }
    return wake;
}

/* Zero division (V810 code 0xff80). The restore PC is the divide's own address;
 * flags, level and the operands are unchanged. With EP already set the
 * exception is duplexed. Returns false when NP is set, where the processor
 * would halt until reset. */
static bool enter_zero_divide(struct pcfx_machine *machine, uint32_t pc,
                              uint32_t *handler)
{
    const uint32_t code = UINT32_C(0xff80);
    uint32_t psw =
        pcfx_machine_read_system_register(machine, PCFX_SYSREG_PSW);
    uint32_t ecr = machine->system_register[PCFX_SYSREG_ECR];
    uint32_t next = machine->system_register[PCFX_SYSREG_PSW];

    if ((psw & PCFX_PSW_NP) != 0U) {
        return false;
    }
    if ((psw & PCFX_PSW_EP) != 0U) {
        machine->system_register[PCFX_SYSREG_FEPC] = pc;
        machine->system_register[PCFX_SYSREG_FEPSW] = psw;
        machine->system_register[PCFX_SYSREG_ECR] =
            (ecr & UINT32_C(0x0000ffff)) | (code << 16);
        machine->system_register[PCFX_SYSREG_PSW] =
            (next & ~PCFX_PSW_AE) | PCFX_PSW_NP | PCFX_PSW_ID;
        *handler = UINT32_C(0xffffffd0);
        return true;
    }
    machine->system_register[PCFX_SYSREG_EIPC] = pc;
    machine->system_register[PCFX_SYSREG_EIPSW] = psw;
    machine->system_register[PCFX_SYSREG_ECR] =
        (ecr & UINT32_C(0xffff0000)) | code;
    machine->system_register[PCFX_SYSREG_PSW] =
        (next & ~PCFX_PSW_AE) | PCFX_PSW_EP | PCFX_PSW_ID;
    *handler = UINT32_C(0xffffff80);
    return true;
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
        } else {
            ++machine->discarded_writes;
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

/* Ports read while no device callbacks are attached. A video controller status
 * read clears its latched events and releases its interrupt line. The encoder
 * status carries the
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
        pcfx_video_advance(machine, machine->clock);
        *value = (uint32_t)pcfx_video_status(&machine->video_raster,
                                             machine->clock) |
                 machine->video_select;
        return true;
    case PCFX_PORT_VDC_A:
    case PCFX_PORT_VDC_B:
        *value = pcfx_video_read_vdc_status(
            machine, address == PCFX_PORT_VDC_B);
        return true;
    case PCFX_PORT_KING_SELECT:
        if (width != 2U) {
            return false;
        }
        pcfx_video_advance(machine, machine->clock);
        *value = machine->king_select;
        if (machine->king_raster_pending) {
            *value |= PCFX_KING_RASTER_STATUS;
            machine->king_raster_pending = false;
        }
        if (machine->drive.interrupt) {
            *value |= PCFX_KING_DRIVE_STATUS;
        }
        pcfx_adpcm_advance(&machine->adpcm, machine->clock);
        if (machine->adpcm.pending) {
            *value |= PCFX_KING_ADPCM_STATUS;
        }
        return true;
    case PCFX_PORT_UNUSED_WORD:
    case PCFX_PORT_UNUSED_WORD + 2U:
        *value = 0U;
        return width == 2U;
    case PCFX_PORT_KING_DATA - 2U: /* drive lines; no sub-channel data */
        *value = drive_lines(&machine->drive);
        return true;
    case PCFX_PORT_KING_DATA:
    case PCFX_PORT_KING_DATA + 2U:
        if (machine->king_select == 0x05U &&
            address != PCFX_PORT_KING_DATA) {
            return take_drive_byte(&machine->drive, value);
        }
        if (machine->king_select <= 0x07U) {
            if (machine->king_select == 0x07U) {
                machine->drive.interrupt = false;
            }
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
 * are handled apart, as are 0x40, 0x44 and the ADPCM registers; KRAM data,
 * unknown numbers and values that enable an interrupt or start a DMA transfer
 * are refused. */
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
    case 0x41U: case 0x42U: case 0x43U:
    case 0x61U:
        return true;
    default:
        return false;
    }
}

/* Registers 0x40 and 0x44. A write of either half of 0x40 acknowledges the
 * raster interrupt. Its low bit enables the RAINBOW transfer, which only feeds
 * the picture in the pinned reference, so nothing the guest can read follows
 * from it and it is not kept. */
static void write_king_raster_register(struct pcfx_machine *machine,
                                       bool high,
                                       uint32_t value)
{
    bool control = machine->king_select == 0x40U;
    /* Lines already passed keep the old setting. */
    pcfx_video_advance(machine, machine->clock);
    if (control) {
        machine->king_raster_pending = false;
        if (!high) {
            machine->king_raster_enabled = (value & UINT32_C(2)) != 0U;
        }
    } else if (!high) {
        machine->king_raster_line = (uint16_t)(value & UINT32_C(0x1ff));
    }
}

/* Derived KING observation: the RAINBOW transfer enable, the retained BG
 * BAT/CG window bases, an incremental KING-memory non-zero count and the
 * first enable event when the transfer enable rises. A refused or kept write
 * is observed alike; no return value, stop record or clock changes. Call only
 * while observation is enabled. */
static void observe_king_write(struct pcfx_machine *machine,
                               bool high,
                               uint32_t value)
{
    struct pcfx_video_observation *observation = &machine->video_observation;
    unsigned select = machine->king_select;
    bool bg_base = select == 0x20U || select == 0x21U ||
                   select == 0x24U || select == 0x25U ||
                   select == 0x28U || select == 0x29U ||
                   select == 0x2aU || select == 0x2bU;
    /* BG0's sub bases only feed the endless-scroll equality gate; the renderer
     * draws from the main bases, so these are kept apart from the scanned
     * window. */
    bool bg0_sub_base = select == 0x22U || select == 0x23U;

    observation->write_pc = machine->pc;
    if (select == 0x0eU) { /* KING memory data: count the store's transition */
        uint16_t before = *king_halfword(machine, machine->king_write_address);
        if (before == 0U && (uint16_t)value != 0U) {
            ++observation->king_nonzero;
        } else if (before != 0U && (uint16_t)value == 0U) {
            --observation->king_nonzero;
        }
        ++observation->king_writes_since_sample;
        observation->rainbow_counts_valid = false;
        return;
    }
    if (select == 0x40U && !high) {
        bool enable = (value & UINT32_C(1)) != 0U;
        if (enable != observation->rainbow_transfer_enable) {
            observation->rainbow_counts_valid = false;
            observation->rainbow_transfer_enable = enable;
            if (enable && observation->rainbow_layer_enable &&
                !observation->enable_seen) {
                observation->enable_seen = true;
                observation->enable_attempt = observation->attempt;
                observation->enable_pc = machine->pc;
                observation->enable_layers |= PCFX_OBSERVE_RAINBOW;
            }
        }
        return;
    }
    if ((bg_base || bg0_sub_base) && !high) {
        unsigned index = select >= 0x2aU ? 3U : (select - 0x20U) / 4U;
        uint32_t base = (value & UINT32_C(0xff)) * UINT32_C(1024);
        if (base >= PCFX_KING_PAGE_HALFWORDS) {
            base = PCFX_KING_PAGE_HALFWORDS - 1U;
        }
        if (bg0_sub_base) {
            if ((select & 1U) != 0U) {
                observation->king_bg_sub_cg = base;
                observation->king_bg_sub_cg_seen = true;
            } else {
                observation->king_bg_sub_bat = base;
                observation->king_bg_sub_bat_seen = true;
            }
        } else if ((select & 1U) != 0U) {
            observation->king_bg_cg[index] = base;
            observation->king_bg_cg_seen[index] = true;
        } else {
            observation->king_bg_bat[index] = base;
            observation->king_bg_bat_seen[index] = true;
        }
    }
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
        ++machine->discarded_writes;
        return true;
    }
    /* Sound registers; they change only what is heard. */
    if (span_fits(address, 2U, PCFX_PORT_PSG_BASE, PCFX_PORT_SOUND_SIZE) &&
        (address & 1U) == 0U) {
        ++machine->discarded_writes;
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
        return pcfx_video_write_encoder(machine, value);
    case PCFX_PORT_BUS_RESET: /* Latch with no modeled reader. */
        ++machine->discarded_writes;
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
        return pcfx_video_write_vdc(machine,
                                    address == PCFX_PORT_VDC_B + 4U, value);
    case PCFX_PORT_KING_SELECT:
        machine->king_select = (uint8_t)(value & UINT32_C(0x7f));
        return true;
    case PCFX_PORT_KING_DATA:
    case PCFX_PORT_KING_DATA + 2U:
        if (machine->king_select <= 0x03U || machine->king_select == 0x07U) {
            if (write_drive_register(&machine->drive, machine->king_select,
                                     address != PCFX_PORT_KING_DATA, value)) {
                return true;
            }
            machine->stop.has_drive_refusal = true;
            machine->stop.drive_command = machine->drive.command[0];
            machine->stop.drive_atn =
                machine->king_select == 1U && (value & PCFX_DRIVE_ATN) != 0U;
            return false;
        }
        /* Observed before the register-specific handling, so registers 0x0e
         * and 0x40 that return early are seen as well. */
        if (machine->video_observation.enabled) {
            observe_king_write(machine, address != PCFX_PORT_KING_DATA, value);
        }
        if (machine->king_select == 0x0eU) { /* KING memory data */
            *king_halfword(machine, machine->king_write_address) =
                (uint16_t)value;
            machine->king_write_address =
                next_king_address(machine->king_write_address);
            return true;
        }
        if (machine->king_select == 0x14U) { /* microprogram data */
            /* The reference stores the low half at the current address and
             * then advances it, wrapping after sixteen entries; a high-half
             * write does nothing. The address is masked at every use. */
            if (address == PCFX_PORT_KING_DATA) {
                uint32_t entry = machine->king_bg0.microprogram_address &
                                 UINT32_C(0x0f);
                machine->king_bg0.microprogram[entry] = (uint16_t)value;
                machine->king_bg0.microprogram_address =
                    (entry + 1U) & UINT32_C(0x0f);
            }
            return true;
        }
        if (machine->king_select == 0x40U || machine->king_select == 0x44U) {
            write_king_raster_register(
                machine, address != PCFX_PORT_KING_DATA, value);
            return true;
        }
        if (pcfx_adpcm_write(&machine->adpcm, machine->clock,
                             machine->king_select,
                             address != PCFX_PORT_KING_DATA, value)) {
            return true;
        }
        keep_king_register(machine, address != PCFX_PORT_KING_DATA, value);
        if (!king_write_is_inert(machine->king_select,
                                 address != PCFX_PORT_KING_DATA, value)) {
            return false;
        }
        uint32_t mask;
        if (king_kept_register(machine, &mask) == NULL) {
            ++machine->discarded_writes;
        }
        return true;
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
    pcfx_video_advance(machine, machine->clock);
    pcfx_adpcm_advance(&machine->adpcm, machine->clock);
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
        pcfx_video_advance(machine, machine->clock);
        pcfx_adpcm_advance(&machine->adpcm, machine->clock);
        advance_pads(machine);
        /* An event can only start work that interrupts later: stay halted. */
        if (irq_accepted_level(machine) == 0U) {
            return PCFX_STEP_OK;
        }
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
            if (!enter_zero_divide(machine, instruction_pc, &next_pc)) {
                return stop_at(machine, PCFX_FAULT_ZERO_DIVIDE,
                               instruction_pc, true, instruction_pc);
            }
            break;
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
        } else if (address == PCFX_MIRRORED_UNUSED_HALFWORD && width == 2U) {
            value = 0U;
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
        if (span_fits(address, width, PCFX_OPEN_BASE, PCFX_OPEN_SIZE) ||
            span_fits(address, width, PCFX_IGNORED_BASE, PCFX_IGNORED_SIZE)) {
            ++machine->discarded_writes;
        } else if (!write_backup(machine, address, width,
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
