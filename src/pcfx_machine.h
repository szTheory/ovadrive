#ifndef PCFX_MACHINE_H
#define PCFX_MACHINE_H

#include "pcfx_disc.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PCFX_RAM_SIZE UINT32_C(0x00200000)
#define PCFX_ROM_BASE UINT32_C(0xfff00000)
#define PCFX_ROM_SIZE UINT32_C(0x00100000)
#define PCFX_RESET_PC UINT32_C(0xfffffff0)
/* Bytes in each of the internal and external backup memories. */
#define PCFX_BACKUP_SIZE UINT32_C(0x8000)
/* Pages of KING memory, and halfwords in each. */
#define PCFX_KING_PAGES UINT32_C(2)
#define PCFX_KING_PAGE_HALFWORDS UINT32_C(0x40000)
/* Halfwords of video memory, and of the sprite table, per video controller. */
#define PCFX_VIDEO_HALFWORDS UINT32_C(0x10000)
#define PCFX_SPRITE_HALFWORDS UINT32_C(256)
/* Master clock ticks in one video line, and lines in a non-interlaced frame. */
#define PCFX_LINE_CLOCKS UINT32_C(1365)
#define PCFX_FRAME_LINES UINT32_C(263)
/* Active display: these ticks of a line, on these lines. */
#define PCFX_ACTIVE_FIRST_TICK UINT32_C(293)
#define PCFX_ACTIVE_LAST_TICK UINT32_C(1316)
#define PCFX_ACTIVE_FIRST_LINE UINT32_C(22)
#define PCFX_ACTIVE_LAST_LINE UINT32_C(261)

/* The largest frame the shared seam declares, its pixel capacity, and the
 * encoder palette entries the machine owns. A frame reports its own width and
 * height so a wider mode is never silently cropped. */
#define PCFX_VIDEO_FRAME_MAX_WIDTH UINT32_C(512)
#define PCFX_VIDEO_FRAME_MAX_HEIGHT UINT32_C(480)
#define PCFX_VIDEO_FRAME_MAX_PIXELS \
    (PCFX_VIDEO_FRAME_MAX_WIDTH * PCFX_VIDEO_FRAME_MAX_HEIGHT)
#define PCFX_VIDEO_PALETTE_ENTRIES UINT32_C(512)

/* VCE picture-mode fields the pinned reference consults: layer enables in
 * 0x7f00, the VDC combine bits 6 and 7, the fast dot clock in bit 3, the
 * interlace mode in bit 1 and the 262-line frame in bit 0. Palette indices are
 * nine bits wide; offset register 0x07 keeps eight. */
#define PCFX_VCE_LAYER_BITS UINT32_C(0x00007f00)
#define PCFX_VCE_VDC_COMBINE UINT32_C(0x000000c0)
#define PCFX_VCE_DOT_CLOCK_FAST UINT32_C(0x00000008)
#define PCFX_VCE_INTERLACE UINT32_C(0x00000002)
#define PCFX_VCE_262_LINES UINT32_C(0x00000001)
#define PCFX_VCE_PALETTE_INDEX_MASK UINT32_C(0x000001ff)
#define PCFX_VCE_PALETTE_OFFSET3_MASK UINT32_C(0x000000ff)

/* Longest drive command block, and the length of its sense reply. */
#define PCFX_DRIVE_COMMAND_SIZE 12U
#define PCFX_DRIVE_SENSE_SIZE 18U

#define PCFX_DIAG_TRACK_SIZE 4096U
#define PCFX_DIAG_SECTOR_SIZE 2048U
#define PCFX_DIAG_FIRST_DATA_DELAY 32U
#define PCFX_DIAG_FRAME_WIDTH 32U
#define PCFX_DIAG_FRAME_HEIGHT 24U
#define PCFX_DIAG_PCM_RATE 48000U
#define PCFX_DIAG_PCM_FRAMES 800U

enum pcfx_fault_cause {
    PCFX_FAULT_NONE = 0,
    PCFX_FAULT_UNALIGNED_FETCH,
    PCFX_FAULT_UNMAPPED_FETCH,
    PCFX_FAULT_UNSUPPORTED_OPCODE,
    PCFX_FAULT_UNMAPPED_STORE,
    PCFX_FAULT_ZERO_DIVIDE,
    PCFX_FAULT_UNMAPPED_LOAD,
    PCFX_FAULT_UNMAPPED_IO,
    /* HALT that nothing modeled can end. */
    PCFX_FAULT_HALT_WITHOUT_WAKE
};

enum pcfx_step_result {
    PCFX_STEP_OK = 0,
    PCFX_STEP_STOPPED
};

/* Port callbacks return false to refuse an access. Word port instructions
 * make two halfword accesses, so there is no 32-bit callback. */
typedef bool (*pcfx_io_read8_fn)(void *context,
                                 uint32_t address,
                                 uint8_t *value);
typedef bool (*pcfx_io_write8_fn)(void *context,
                                  uint32_t address,
                                  uint8_t value);
typedef bool (*pcfx_io_read16_fn)(void *context,
                                  uint32_t address,
                                  uint16_t *value);
typedef bool (*pcfx_io_write16_fn)(void *context,
                                   uint32_t address,
                                   uint16_t value);

/* One ADPCM channel: its registers, the KING memory address being played, the
 * end and midpoint flags and the sample inside the current halfword. */
struct pcfx_adpcm_channel {
    uint32_t start; /* In units of 256 halfwords. */
    uint32_t end;
    uint32_t middle; /* In units of 64 halfwords. */
    uint32_t play;
    uint16_t mode;
    uint8_t status;
    uint8_t sample;
};

/* ADPCM playback. All zero is cold reset: both channels off, tick 0 next. */
struct pcfx_adpcm {
    uint64_t tick; /* The next half line tick. */
    uint8_t control; /* Channel enables and the rate. */
    uint8_t wait; /* Ticks before the next sample. */
    bool pending; /* The interrupt request. */
    struct pcfx_adpcm_channel channel[2];
};

/* Where the video encoder's raster is. All zero is cold reset: line 0 of an
 * even field, starting at clock 0, in picture mode 0. */
struct pcfx_video_raster {
    uint64_t line_start; /* Master clock ticks. */
    uint16_t line;
    uint8_t mode; /* Picture mode bits 0 (262 lines) and 1 (interlace). */
    bool interlaced; /* Mode bit 1 as sampled at the last frame start. */
    bool field_is_odd;
};

/* Layer bits for the derived observation block, in reporting order. */
#define PCFX_OBSERVE_VDC_A UINT32_C(0x01)
#define PCFX_OBSERVE_VDC_B UINT32_C(0x02)
#define PCFX_OBSERVE_BG0 UINT32_C(0x04)
#define PCFX_OBSERVE_BG1 UINT32_C(0x08)
#define PCFX_OBSERVE_BG2 UINT32_C(0x10)
#define PCFX_OBSERVE_BG3 UINT32_C(0x20)
#define PCFX_OBSERVE_RAINBOW UINT32_C(0x40)

/* Derived video state a host tool may observe: booleans, counts, guest
 * attempts and PCs only, never a register word, a halfword or a hash. The
 * guest cannot read it and nothing depends on it until a host tool enables it
 * after a cold reset. All zero at every cold reset. */
struct pcfx_video_observation {
    bool enabled;
    uint32_t attempt;  /* The step the observer is currently inside. */
    uint32_t write_pc; /* The PC of the last observed write. */
    bool enable_seen;
    uint32_t enable_attempt;
    uint32_t enable_pc;
    uint32_t enable_layers;
    bool nonuniform_seen;
    uint32_t nonuniform_attempt;
    uint32_t nonuniform_pc;
    uint32_t nonuniform_layers;
    bool vdc_enabled[2];
    uint32_t vdc_nonzero[2];
    uint32_t vdc_distinct[2];
    bool bg_enabled[4];
    uint32_t bg_nonzero[4];
    uint32_t bg_distinct[4];
    bool vce_vdc_bg_enable;
    bool vce_vdc_spr_enable;
    bool rainbow_transfer_enable;
    bool rainbow_layer_enable;
    uint32_t king_nonzero;
    uint32_t rainbow_nonzero;
    uint32_t rainbow_distinct;
    bool rainbow_counts_valid;
    bool king_bg_bat_seen[4];
    bool king_bg_cg_seen[4];
    /* Each main base is a halfword index into the KING page the retained page
     * setting selects (page 1 when bit 0x10 is set), derived from the eight-bit
     * register at 1024 halfwords (2 KiB) per register unit, as the reference
     * and the renderer address it. The BG0 sub bases (registers 0x22 and 0x23)
     * are retained separately: the renderer draws from the main bases above
     * and consults the sub bases only for the endless-scroll equality gate, so
     * a sub write must never redirect the scanned main window. */
    uint32_t king_bg_bat[4];
    uint32_t king_bg_cg[4];
    bool king_bg_sub_bat_seen;
    bool king_bg_sub_cg_seen;
    uint32_t king_bg_sub_bat;
    uint32_t king_bg_sub_cg;
    uint32_t king_writes_since_sample;
};

/* Machine-owned frame and compositor state. All zero is cold reset: the seam
 * is disabled and no frame has been composed. A host sets enabled after a cold
 * reset; the guest cannot read the block. pixels holds the last completed
 * frame as XRGB8888, a little-endian uint32_t of 0x00RRGGBB, row-major with no
 * padding. palette, compositor_control, compositor_priority, palette_offsets
 * and palette_write_offset are populated only by guest VCE writes to encoder
 * registers 0x00 to 0x02 and 0x04 to 0x09, so all zero is exactly the cold
 * reset state. bg0_masked is host-only: it is never guest-writable, changes no
 * guest state, and zero at cold reset means a KING BG0 layer is composed. The
 * machine is single-threaded: composition publishes valid and
 * counter after the pixels, so a consumer that sees them sees a complete
 * frame. sizeof(struct pcfx_machine) grows by about 984 KB (about 28 percent),
 * so machines stay heap-allocated and are never declared on the stack. */
struct pcfx_video_frame {
    bool enabled;
    bool valid;       /* A frame has been composed since enable/reset. */
    /* Host-only stock-ablation mask for the composed KING BG0 layer: a host may
     * set it to suppress the layer without changing any guest state or the
     * retained registers. Zero at cold reset means the layer is composed. */
    bool bg0_masked;
    uint64_t counter; /* Completed frames; monotonic. */
    uint16_t width;   /* Pixels per row in the last completed frame. */
    uint16_t height;  /* Rows in the last completed frame. */
    uint16_t compositor_control;
    uint16_t compositor_priority[2]; /* VCE registers 0x08 and 0x09. */
    uint16_t palette_offsets[4];     /* VCE registers 0x04 to 0x07. */
    uint16_t palette_write_offset;   /* VCE register 0x01, nine bits. */
    bool palette_entry_zero_written; /* Entry 0 was written since reset. */
    uint16_t palette[PCFX_VIDEO_PALETTE_ENTRIES];
    uint32_t pixels[PCFX_VIDEO_FRAME_MAX_PIXELS];
};

/* What a successful frame copy-out reports. All four fields describe the same
 * completed frame the pixels came from. */
struct pcfx_video_frame_view {
    size_t width;
    size_t height;
    size_t pixel_count;
    uint64_t counter;
};

struct pcfx_stop {
    enum pcfx_fault_cause cause;
    uint32_t pc;
    bool has_address;
    uint32_t address;
    uint8_t opcode; /* Set for every stop after a successful fetch. */
    /* The selected KING register, set only for an access the built-in KING
     * data port refused. No other guest value is recorded. */
    bool has_king_register;
    uint8_t king_register;
    /* For a refused drive register write only: the command byte of the last
     * command block, and whether the write raised ATN. */
    bool has_drive_refusal;
    uint8_t drive_command;
    bool drive_atn;
};

enum pcfx_drive_phase {
    PCFX_DRIVE_BUS_FREE = 0,
    PCFX_DRIVE_COMMAND,
    PCFX_DRIVE_DATA_IN,
    PCFX_DRIVE_STATUS,
    PCFX_DRIVE_MESSAGE_IN
};

/* The CD drive, tray closed, with the console's side of its bus. All zero
 * after a cold reset: no disc, no read in progress. */
struct pcfx_drive {
    enum pcfx_drive_phase phase;
    /* Lines the console drives: SEL 0x04, ACK 0x10, RST 0x80. */
    uint8_t control;
    /* The data lines, driven by whichever side wrote them last. */
    uint8_t data;
    bool req;
    /* What the console reads back from its control, mode and expected phase
     * registers. */
    uint8_t console;
    uint8_t mode;
    uint8_t expected_phase;
    /* Byte-by-byte receive, under mode bit 1: started by register 0x07, a byte
     * is ready, and the last byte taken. */
    bool receiving;
    bool byte_ready;
    uint8_t received;
    /* Raised by a request outside the expected phase, under mode bit 1. */
    bool interrupt;
    uint8_t command[PCFX_DRIVE_COMMAND_SIZE];
    uint8_t command_length;
    /* The single DATA_IN source: INQUIRY, READ TOC, MODE SENSE, the copied
     * sense reply and the current READ sector all fill response, and the
     * console takes response[response_position] until response_length. */
    uint8_t response[PCFX_DISC_USER_SIZE];
    size_t response_length;
    size_t response_position;
    /* One sector of read data, the only source the DMA start drains. A READ
     * fills it through pcfx_disc_read_logical_sector_checked; fifo_position
     * counts the bytes the DMA has taken and never passes fifo_length. */
    uint8_t fifo[PCFX_DISC_USER_SIZE];
    size_t fifo_position;
    size_t fifo_length;
    /* The logical LBA the next refill reads, the sectors left in this READ,
     * and the sectors served since cold reset. read_active marks a READ whose
     * FIFO still has sectors to refill. */
    uint32_t next_lba;
    uint32_t remaining_sectors;
    uint32_t sectors_served;
    bool read_active;
    /* Pending sense, returned and cleared by request sense. */
    uint8_t sense_key;
    uint8_t sense_code;
};

/* A video display controller without its memory. All zero after a cold
 * reset. */
struct pcfx_vdc {
    uint16_t control;        /* Register 0x05, refused enables never set. */
    uint16_t vertical_sync;  /* Register 0x0C: width bits 0-4, start 8-15. */
    uint16_t display_height; /* Register 0x0D, bits 0-8. */
    uint16_t write_address;  /* Register 0x00. */
    uint16_t transfer_control; /* Register 0x0F. */
    uint16_t copy_source;      /* Register 0x10. */
    uint16_t copy_destination; /* Register 0x11. */
    uint16_t copy_length;      /* Register 0x12: halfwords left, less 1. */
    uint16_t table_source;     /* Register 0x13. */
    bool table_requested; /* A sprite table transfer waits for the blank. */
    bool table_running;
    uint64_t table_done; /* Clock at which the running transfer ends. */
    bool copy_requested; /* A copy waits for the gate. */
    bool copy_running;
    bool copy_gate; /* Closed at reset. */
    uint32_t copy_step_clocks; /* Master clocks a halfword. */
    uint64_t copy_due;         /* Clock at which the next one is copied. */
    /* A data write held until the running transfers end. */
    bool write_held;
    uint16_t held_address;
    uint16_t held_value;
    /* Bits 3 (table done), 4 (copy done) and 5 (blank); a read clears. */
    uint8_t status;
};

/* KING BG0 state: the retained half of KING registers 0x12 to 0x16, 0x20 to
 * 0x23, 0x2C and 0x30/0x31. Each field is masked exactly as the pinned
 * reference masks the register: 0x12 keeps all 16 bits, 0x13 and 0x16 keep
 * four, 0x20 to 0x23 keep eight (the reference declares them uint8, so their
 * high half is a no-op), 0x2C keeps all 16 and 0x30/0x31 keep eleven. They are
 * stored as uint32_t so the generic half writer can apply the mask after the
 * shifted write. Register 0x14 is the sixteen-halfword microprogram, stored at
 * microprogram_address and then auto-incremented. All zero is cold reset,
 * which draws nothing. The guest cannot read any of these fields. */
struct pcfx_king_bg0 {
    uint32_t priority;            /* 0x12: BG draw priorities, full 16 bits. */
    uint32_t microprogram_address; /* 0x13: 4 bits. */
    uint32_t scroll_mode;         /* 0x16: 4 bits. */
    uint32_t bat_base;            /* 0x20 low half: 8 bits. */
    uint32_t cg_base;             /* 0x21 low half: 8 bits. */
    uint32_t sub_bat_base;        /* 0x22 low half: 8 bits. */
    uint32_t sub_cg_base;         /* 0x23 low half: 8 bits. */
    uint32_t size;                /* 0x2C: full 16 bits. */
    uint32_t x_scroll;            /* 0x30: 11 bits. */
    uint32_t y_scroll;            /* 0x31: 11 bits. */
    uint16_t microprogram[16];    /* 0x14: sixteen halfwords. */
};

/* One pad port's scan. All zero after a cold reset. */
struct pcfx_pad_scan {
    uint64_t done_clock; /* When the running scan latches, or 0 for none. */
    uint8_t control;     /* Low three bits; bit 0 starts a scan. */
    bool latched;        /* A finished scan not yet read. */
    /* The reference-exact halves captured when the scan latches: the 16-bit
     * button word and the 0xF signature nibble. Both zero while no controller
     * is attached. */
    uint16_t data_low;
    uint16_t data_high;
};

/* Internal per-instance state. ROM bytes are borrowed and immutable. */
struct pcfx_machine {
    const uint8_t *rom;
    size_t rom_size;
    uint32_t pc;
    uint32_t gpr[32];
    uint16_t current_instruction;
    bool flag_cy;
    bool flag_ov;
    bool flag_sign;
    bool flag_zero;
    /* Indexed by system register number. The PSW slot omits the four
     * arithmetic flags, which live only in the bools above. */
    uint32_t system_register[32];
    pcfx_io_read8_fn io_read8;
    pcfx_io_write8_fn io_write8;
    pcfx_io_read16_fn io_read16;
    pcfx_io_write16_fn io_write16;
    void *io_context;
    /* The console timer, served by the built-in ports: control (bit 0
     * interrupt enable, bit 1 run, bit 2 interrupt request), period in timer
     * ticks (0 is 65536), master clocks left in the running period and the
     * clock at the last update. */
    uint8_t timer_control;
    uint16_t timer_period;
    uint32_t timer_counter;
    uint64_t timer_clock;
    /* The interrupt controller: mask (7 bits after a write, 1 masks) and the
     * two priority registers. */
    uint16_t irq_mask;
    uint16_t irq_priority[2];
    /* Set by HALT until an interrupt is accepted. */
    bool halted;
    /* Built-in port latches, used only while io_context is NULL. */
    uint8_t king_select;
    struct pcfx_adpcm adpcm;
    uint8_t vdc_select[2];
    struct pcfx_vdc vdc[2];
    struct pcfx_pad_scan pad_scan[2];
    /* Per-port controller: the 12-bit button word the host supplies and whether
     * a controller is attached. Zero after a cold reset means no controller,
     * which keeps the idle ports reading 0/0. */
    uint16_t pad_buttons[2];
    bool pad_attached[2];
    /* Served by the built-in KING ports. */
    struct pcfx_drive drive;
    /* The disc the drive reads through. Borrowed from the host adapter: the
     * machine never opens a file. All zero is no disc (present false); the
     * host loads a view after reset with pcfx_machine_load_disc. */
    struct pcfx_disc_view disc;
    /* KING registers the guest can read back: DMA address (18 bits) and size
     * (even, 18 bits), KRAM read and write address, page setting, background
     * mode (16 bits) and microprogram control (1 bit). KING memory accesses
     * use and advance the two addresses: halfword index in bits 0 to 17,
     * signed 10-bit step in bits 18 to 27, page in bit 31. The BG0 block below
     * holds the rest of the BG0 registers the reference draws from; it is kept
     * but not guest-readable. */
    uint32_t king_dma_address;
    uint32_t king_dma_size;
    /* The DMA byte latch, the interrupt the size-0 drain raises, and the
     * status bit 1 an accepted 0x0B start arms for the 0x600 report. */
    bool king_dma_latch_valid;
    uint8_t king_dma_latch;
    bool king_dma_interrupt;
    bool king_dma_status_bit1;
    uint32_t king_read_address;
    uint32_t king_write_address;
    uint32_t king_page_setting;
    uint32_t king_background_mode;
    uint32_t king_program_control;
    /* The KING BG0 registers the reference's BG0 draw reads. */
    struct pcfx_king_bg0 king_bg0;
    /* The KING's raster line interrupt: register 0x40 bit 1, register 0x44's
     * line and the flag a status read clears. */
    bool king_raster_enabled;
    bool king_raster_pending;
    uint16_t king_raster_line;
    /* Video encoder register select, returned by the status read. */
    uint8_t video_select;
    struct pcfx_video_raster video_raster;
    /* Picture mode bit 3: a video clock is 3 master clocks in place of 4. */
    bool video_fast_dots;
    /* Derived observation a host tool opts into after a cold reset. */
    struct pcfx_video_observation video_observation;
    /* Machine-owned frame and compositor seam, gated off until a host enables
     * it after a cold reset. Kept immediately after the observation block so
     * the derived-state span is contiguous. */
    struct pcfx_video_frame video_frame;
    /* Backup memory write enables: bit 0 internal, bit 1 external. */
    uint8_t backup_control;
    /* Blank at every cold reset; nothing is persisted. */
    uint8_t backup_internal[PCFX_BACKUP_SIZE];
    uint8_t backup_external[PCFX_BACKUP_SIZE];
    /* Guest time since cold reset in console master clock ticks (nominally
     * 21.47727 MHz). Executed instructions advance it, and a halted step
     * moves it to the timer expiry or vertical blank that wakes the CPU. */
    uint64_t clock;
    /* Writes accepted and then thrown away since cold reset: a count only,
     * which the guest cannot read and nothing depends on. */
    uint64_t discarded_writes;
    bool stopped;
    struct pcfx_stop stop;
    /* Blank at every cold reset. */
    uint16_t king_memory[PCFX_KING_PAGES][PCFX_KING_PAGE_HALFWORDS];
    uint16_t video_memory[2][PCFX_VIDEO_HALFWORDS];
    uint16_t sprite_table[2][PCFX_SPRITE_HALFWORDS];
    uint8_t ram[PCFX_RAM_SIZE];
};

enum pcfx_diag_guest {
    PCFX_DIAG_GUEST_READ6 = 0,
    PCFX_DIAG_GUEST_BAD_COMMAND
};

enum pcfx_diag_phase {
    PCFX_DIAG_PHASE_IDLE = 0,
    PCFX_DIAG_PHASE_COMMAND,
    PCFX_DIAG_PHASE_DATA_IN,
    PCFX_DIAG_PHASE_STATUS,
    PCFX_DIAG_PHASE_MESSAGE,
    PCFX_DIAG_PHASE_COMPLETE,
    PCFX_DIAG_PHASE_FAULT
};

enum pcfx_diag_state {
    PCFX_DIAG_RUNNING = 0,
    PCFX_DIAG_GUEST_COMPLETE,
    PCFX_DIAG_GUEST_STOPPED,
    PCFX_DIAG_BUDGET_EXHAUSTED,
    PCFX_DIAG_NOT_READY
};

enum pcfx_diag_fault {
    PCFX_DIAG_FAULT_NONE = 0,
    PCFX_DIAG_FAULT_UNALIGNED_IO,
    PCFX_DIAG_FAULT_UNSUPPORTED_IO,
    PCFX_DIAG_FAULT_ILLEGAL_IO
};

/* Output spans are borrowed from an instance and remain valid until its next
 * advance, reset, load, or destroy call. Guest work counts successful V810
 * instructions; PCM frames and XRGB8888 pixels are host-output units. */
struct pcfx_diag_snapshot {
    enum pcfx_diag_phase phase;
    enum pcfx_fault_cause fault;
    enum pcfx_diag_fault diagnostic_fault;
    uint32_t pc;
    bool has_fault_address;
    uint32_t fault_address;
    uint16_t instruction_word;
    bool stopped;
    uint64_t guest_work;
    uint32_t guest_sector_bytes;
    uint32_t acknowledged_sector_bytes;
    uint32_t guest_sector_sum;
    uint32_t guest_completion_marker;
    uint16_t command_bytes[6];
    uint8_t command_byte_count;
    uint64_t command_accepted_guest_work;
    uint64_t first_data_guest_work;
    uint8_t completion_status;
    uint8_t completion_message;
    uint32_t data_delay_remaining;
    bool req;
    bool irq_asserted;
    uint32_t irq_assertions;
    uint32_t irq_acknowledgements;
    bool irq_clear_during_data;
    bool irq_asserted_for_status;
    bool irq_cleared_by_register_ack;
    uint32_t request_assertions;
    uint32_t acknowledge_rises;
    uint32_t acknowledge_falls;
    uint32_t invalid_handshakes;
    uint8_t phase_order_count;
    enum pcfx_diag_phase phase_order[6];
    uint32_t pad_scans;
    uint16_t pad_low[3];
    uint16_t pad_high[3];
    uint32_t pad_status_acknowledgements;
    /* VCE entry 0 in Y8/U4/V4 register order. */
    uint16_t palette_entry_zero;
    uint16_t psg_frequency;
    uint8_t psg_control;
    uint8_t psg_waveform_first_sample;
    const uint32_t *xrgb8888;
    size_t pixel_count;
    size_t frame_width;
    size_t frame_height;
    const int16_t *pcm_stereo;
    size_t pcm_frames;
    uint32_t pcm_rate;
};

struct pcfx_diagnostic;

struct pcfx_diagnostic *pcfx_diagnostic_create(enum pcfx_diag_guest guest);
void pcfx_diagnostic_destroy(struct pcfx_diagnostic *diagnostic);
bool pcfx_diagnostic_load_track(struct pcfx_diagnostic *diagnostic,
                                const uint8_t *bytes,
                                size_t size);
bool pcfx_diagnostic_reset(struct pcfx_diagnostic *diagnostic);
enum pcfx_diag_state pcfx_diagnostic_advance(
    struct pcfx_diagnostic *diagnostic,
    uint32_t pad_mask,
    uint32_t instruction_budget);
bool pcfx_diagnostic_snapshot(const struct pcfx_diagnostic *diagnostic,
                             struct pcfx_diag_snapshot *snapshot);

bool pcfx_machine_reset(struct pcfx_machine *machine,
                        const uint8_t *rom,
                        size_t rom_size);
/* Copies a disc view into the machine, which must have been reset first. A
 * NULL or absent view clears the disc. The view's descriptor stays owned by
 * the caller and must outlive the machine. */
bool pcfx_machine_load_disc(struct pcfx_machine *machine,
                            const struct pcfx_disc_view *view);
/* Sets one port's controller word, which the machine captures at the next scan
 * latch rather than at scan start. A null machine or a port above 1 is
 * ignored. buttons is masked to the 12 defined pad bits. The controller stays
 * attached until the next reset. */
void pcfx_machine_set_pad(struct pcfx_machine *machine,
                          unsigned port,
                          uint16_t buttons);
enum pcfx_step_result pcfx_machine_step(struct pcfx_machine *machine);
/* The index is masked to five bits. A null machine reads zero. */
uint32_t pcfx_machine_read_system_register(const struct pcfx_machine *machine,
                                           unsigned index);
/* Advances the raster to a clock value, which must not be earlier than the
 * last one given, and returns the video encoder status there: the line number
 * in bits 5 to 13, the odd field in bit 14 and the active display in bit 15.
 * Bits 0 to 4 are zero. */
uint16_t pcfx_video_status(struct pcfx_video_raster *raster, uint64_t clock);
bool pcfx_machine_read_ram_word(const struct pcfx_machine *machine,
                                uint32_t address,
                                uint32_t *value);
/* Copies the last completed frame into the caller's buffer as XRGB8888,
 * 0x00RRGGBB row-major with no padding, exactly width * height pixels.
 * capacity is in pixels. Returns false and writes neither pixels nor view when
 * machine, pixels or view is null, the seam is disabled, no frame is valid, a
 * dimension is zero or past the fixed maxima, or capacity is smaller than
 * width * height. It changes no byte of the machine: it advances no raster,
 * reads no port or status path and does not touch guest memory. It neither
 * consumes nor clears the frame, so two calls return the same pixels; detect a
 * new frame by comparing view->counter with the previous successful call. */
bool pcfx_machine_capture_frame(const struct pcfx_machine *machine,
                                uint32_t *pixels,
                                size_t capacity,
                                struct pcfx_video_frame_view *view);

#endif
