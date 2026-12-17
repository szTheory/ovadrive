/* Private to the machine: ADPCM playback as the guest can observe it. */
#ifndef PCFX_ADPCM_H
#define PCFX_ADPCM_H

#include "pcfx_machine.h"

/* Brings playback up to a clock. */
void pcfx_adpcm_advance(struct pcfx_adpcm *adpcm, uint64_t clock);
/* One half of a playback register, 0x50 to 0x52 or 0x58 to 0x5E. False for
 * any other number. */
bool pcfx_adpcm_write(struct pcfx_adpcm *adpcm,
                      uint64_t clock,
                      unsigned select,
                      bool high,
                      uint32_t value);
/* Register 0x53, which clears the flags and the interrupt it reports. */
uint32_t pcfx_adpcm_read_status(struct pcfx_adpcm *adpcm, uint64_t clock);
/* The clock at which playback next raises its interrupt, or UINT64_MAX. */
uint64_t pcfx_adpcm_next_event(const struct pcfx_adpcm *adpcm);

#endif
