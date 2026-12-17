/* Private to the machine: the video side behind its ports. */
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
/* Encoder register data. Only the picture mode changes anything the guest can
 * observe, from the next line on; the palette, priority, chroma key and blend
 * registers are only kept for the display. Undefined numbers are refused. */
bool pcfx_video_write_encoder(struct pcfx_machine *machine, uint32_t value);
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

#endif
