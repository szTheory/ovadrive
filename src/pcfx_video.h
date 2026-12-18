/* The machine's video side behind its ports, and the host-facing derived
 * queries the core and the tools share. */
#ifndef PCFX_VIDEO_H
#define PCFX_VIDEO_H

#include "pcfx_machine.h"

/* Brings the raster up to a clock one line at a time, latching each enabled
 * event it passes. Every raster advance in the machine goes through here, so
 * none is missed. */
void pcfx_video_advance(struct pcfx_machine *machine, uint64_t clock);
/* A video controller data write at the low port, for the selected register.
 * A byte write sets the whole register to the byte. False refuses the
 * write. */
bool pcfx_video_write_vdc(struct pcfx_machine *machine,
                          unsigned chip,
                          uint32_t value);
/* Encoder register data. Registers 0x00 to 0x02 and 0x04 to 0x09 are retained
 * unconditionally, whatever the frame seam's enabled flag: register 0 is the
 * full 16-bit picture mode, 0x01 the nine-bit palette write offset, 0x02 a
 * palette entry stored at that offset with the hardware auto-increment, 0x04 to
 * 0x06 the first three palette offsets and 0x07 the fourth, kept to eight bits,
 * 0x08 the first layer-priority word kept to 0x0777 and 0x09 the second kept to
 * 0x7777. Registers 0x0A to 0x15 are accepted and counted as discarded. 0x03
 * and any number greater than 0x15 are refused. Only the picture mode changes
 * anything the guest can observe, from the next line on. VDC color depth stays
 * in the VDC control register the machine already retains. */
bool pcfx_video_write_encoder(struct pcfx_machine *machine, uint32_t value);

/* Decodes one retained VCE picture-mode word. Each of these reads only its
 * argument and writes nothing; the guest cannot read the retained block. */
/* Whether any layer-enable bit (0x7f00) is set, so the compositor renders the
 * backdrop rather than a disabled frame. */
bool pcfx_vce_any_layer(uint16_t control);
/* The layer-enable bits, 0x7f00. */
uint16_t pcfx_vce_layer_bits(uint16_t control);
/* Picture mode bit 3: a video clock is three master clocks in place of four. */
bool pcfx_vce_fast_dot_clock(uint16_t control);
/* Picture mode bit 1: the two-field interlace mode. */
bool pcfx_vce_interlaced(uint16_t control);
/* 262 lines when picture mode bit 0 is set, else 263. */
uint16_t pcfx_vce_frame_lines(uint16_t control);
/* Picture mode bits 6 and 7: how the VCE combines the two video controllers. */
uint16_t pcfx_vce_vdc_combine(uint16_t control);
/* Whether two consecutive composed frames are pixel-for-pixel identical.
 * Both arguments are XRGB8888 frames of pixel_count pixels, as
 * pcfx_machine_capture_frame copies them out. Reads only the two buffers: no
 * machine argument, no retained state, no host call, no allocation. A null
 * pointer is not stable; pixel_count is in pixels. */
bool pcfx_video_frame_stable(const uint32_t *previous,
                             const uint32_t *current,
                             size_t pixel_count);
/* Whether the retained state passes every reference gate and every
 * CanDrawBG_Fast condition for BG0, so the next composition draws the layer.
 * Reads retained state only; changes nothing. */
bool pcfx_bg0_simple_eligible(const struct pcfx_machine *machine);
/* A status read, which clears the latched events. */
uint32_t pcfx_video_read_vdc_status(struct pcfx_machine *machine,
                                    unsigned chip);
/* Whether a controller's interrupt line is up. */
bool pcfx_video_interrupt(const struct pcfx_machine *machine, unsigned chip);
/* The next clock at which the raster reaches the KING's enabled interrupt
 * line, or UINT64_MAX. */
uint64_t pcfx_video_next_raster_line(const struct pcfx_machine *machine);
/* The next clock at which a controller can move toward raising its line, or
 * UINT64_MAX. Later than the clock the machine was advanced to; the line may
 * still be down there. */
uint64_t pcfx_video_next_event(const struct pcfx_machine *machine,
                               unsigned chip);
/* Records a controller's kept control word: the per-chip display enable and
 * the first enable event. Call only while observation is enabled. */
void pcfx_video_observe_vdc_control(struct pcfx_machine *machine,
                                    unsigned chip,
                                    uint16_t word);
/* Records the encoder picture mode's global composition and layer enables.
 * Call only while observation is enabled. */
void pcfx_video_observe_vce_mode(struct pcfx_machine *machine, uint32_t word);
/* Samples the frame predicate at the raster line-0 wrap. Call only while
 * observation is enabled; it changes no raster, clock or status. */
void pcfx_video_observe_frame(struct pcfx_machine *machine);
/* Composes a frame at the raster line-0 wrap. Call only at the line-0 wrap
 * while video_frame.enabled; it writes only machine->video_frame, reads no
 * port or status path, advances no raster or clock, and makes no host call. It
 * fills the frame with the converted entry-0 backdrop and may draw KING BG0
 * over it from retained state when the reference's conventional fast-path gate
 * accepts either decoded branch: mode 2 with BAT bit 3, or mode 5 without it. A
 * frame that gate declines is the backdrop alone. The host-only bg0_masked
 * field inside the frame block can suppress either branch without changing any
 * guest state or retained register. */
void pcfx_video_compose_frame(struct pcfx_machine *machine);

#endif
