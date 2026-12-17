/* Private to the machine: the video side behind its ports. */
#ifndef PCFX_VIDEO_H
#define PCFX_VIDEO_H

#include "pcfx_machine.h"

/* Brings the raster up to a clock one line at a time, latching each enabled
 * event it passes. Every raster advance in the machine goes through here, so
 * none is missed. */
void pcfx_video_advance(struct pcfx_machine *machine, uint64_t clock);
/* A video controller data write at the low port. The control and vertical
 * timing registers are kept for the vertical blank interrupt; a byte write
 * replaces the low half. False refuses the write. */
bool pcfx_video_write_vdc(struct pcfx_machine *machine,
                          unsigned chip,
                          uint32_t width,
                          uint32_t value);
/* Encoder register data. Only the picture mode changes anything the guest can
 * observe, from the next line on; the palette, priority, chroma key and blend
 * registers are only kept for the display. Undefined numbers are refused. */
bool pcfx_video_write_encoder(struct pcfx_machine *machine, uint32_t value);
/* A status read, which clears the latched events. */
uint32_t pcfx_video_read_vdc_status(struct pcfx_machine *machine,
                                    unsigned chip);
/* Whether a controller's interrupt line is up. */
bool pcfx_video_interrupt(const struct pcfx_machine *machine, unsigned chip);
/* The next clock at which a controller raises its line, or UINT64_MAX. */
uint64_t pcfx_video_next_event(const struct pcfx_machine *machine,
                               unsigned chip);

#endif
