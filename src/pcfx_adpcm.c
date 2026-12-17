/* ADPCM playback: two channels walk KING memory on the machine clock and flag
 * their end and midpoint addresses. Nothing reads the samples, since sound
 * output is not modeled. Follows the pinned reference's behavior. */
#include "pcfx_adpcm.h"

/* Ticks come every half video line: tick k is due at clock (1365 k + 3) / 2. */
#define PCFX_ADPCM_TICK_HALF_CLOCKS UINT64_C(1365)
/* Play steps in two passes over a half of KING memory, so a flag that is not
 * reached within them never is. */
#define PCFX_ADPCM_SEARCH_STEPS UINT32_C(0x100000)

/* Buffer mode bits: loop, end interrupt, midpoint interrupt. */
#define PCFX_ADPCM_LOOP UINT16_C(1)
#define PCFX_ADPCM_END_IRQ UINT16_C(2)
#define PCFX_ADPCM_MIDDLE_IRQ UINT16_C(4)

static uint64_t tick_clock(uint64_t tick)
{
    return (tick * PCFX_ADPCM_TICK_HALF_CLOCKS + 3U) / 2U;
}

/* Fetches one halfword's address: it moves inside its half of KING memory,
 * then the end or the midpoint is flagged. */
static void fetch(struct pcfx_adpcm *adpcm, unsigned channel)
{
    struct pcfx_adpcm_channel *voice = &adpcm->channel[channel];
    uint32_t end = ((voice->end + 1U) & UINT32_C(0x1ffff)) |
                   (voice->end & UINT32_C(0x20000));

    voice->play = (voice->play & UINT32_C(0x20000)) |
                  ((voice->play + 1U) & UINT32_C(0x1ffff));
    if (voice->play == end) {
        if ((voice->mode & PCFX_ADPCM_LOOP) != 0U) {
            voice->play = voice->start << 8;
        } else {
            adpcm->control &= (uint8_t)~(1U << channel);
        }
        voice->status |= 1U;
        adpcm->pending |= (voice->mode & PCFX_ADPCM_END_IRQ) != 0U;
    } else if (voice->play == voice->middle << 6) {
        voice->status |= 2U;
        adpcm->pending |= (voice->mode & PCFX_ADPCM_MIDDLE_IRQ) != 0U;
    }
}

/* One sample period. A halfword holds four samples, and a channel stopped
 * inside one still finishes it. */
static void play_step(struct pcfx_adpcm *adpcm)
{
    for (unsigned channel = 0U; channel < 2U; ++channel) {
        struct pcfx_adpcm_channel *voice = &adpcm->channel[channel];
        if (voice->sample != 0U ||
            (adpcm->control & (1U << channel)) != 0U) {
            if (voice->sample == 0U) {
                fetch(adpcm, channel);
            }
            voice->sample = (uint8_t)((voice->sample + 1U) & 3U);
        }
    }
}

/* Control bits 2 and 3 give the ticks in a sample period. */
static unsigned period_ticks(const struct pcfx_adpcm *adpcm)
{
    return 1U << ((adpcm->control >> 2) & 3U);
}

void pcfx_adpcm_advance(struct pcfx_adpcm *adpcm, uint64_t clock)
{
    while (tick_clock(adpcm->tick) <= clock) {
        if (adpcm->wait == 0U) {
            play_step(adpcm);
            adpcm->wait = (uint8_t)period_ticks(adpcm);
        }
        --adpcm->wait;
        ++adpcm->tick;
    }
}

bool pcfx_adpcm_write(struct pcfx_adpcm *adpcm,
                      uint64_t clock,
                      unsigned select,
                      bool high,
                      uint32_t value)
{
    struct pcfx_adpcm_channel *voice = &adpcm->channel[(select >> 2) & 1U];
    unsigned shift = high ? 16U : 0U;
    uint32_t keep = ~(UINT32_C(0xffff) << shift);
    uint32_t bits = value << shift;

    /* Samples already played keep the old setting. */
    pcfx_adpcm_advance(adpcm, clock);
    switch (select) {
    case 0x50U: /* a channel enabled again starts from its start address */
        if (!high) {
            for (unsigned channel = 0U; channel < 2U; ++channel) {
                if (((value & ~(uint32_t)adpcm->control) &
                     (1U << channel)) != 0U) {
                    adpcm->channel[channel].play =
                        adpcm->channel[channel].start << 8;
                }
            }
            adpcm->control = (uint8_t)(value & UINT32_C(0xf));
        }
        return true;
    case 0x51U: case 0x52U:
        if (!high) {
            adpcm->channel[select - 0x51U].mode = (uint16_t)value;
        }
        return true;
    case 0x58U: case 0x5cU:
        voice->start = ((voice->start & keep) | bits) & UINT32_C(0x3ff);
        return true;
    case 0x59U: case 0x5dU:
        voice->end = ((voice->end & keep) | bits) & UINT32_C(0x3ffff);
        return true;
    case 0x5aU: case 0x5eU:
        voice->middle = ((voice->middle & keep) | bits) & UINT32_C(0xfff);
        return true;
    default:
        return false;
    }
}

uint32_t pcfx_adpcm_read_status(struct pcfx_adpcm *adpcm, uint64_t clock)
{
    uint32_t status;

    pcfx_adpcm_advance(adpcm, clock);
    status = (uint32_t)adpcm->channel[0].status |
             ((uint32_t)adpcm->channel[1].status << 2);
    adpcm->channel[0].status = 0U;
    adpcm->channel[1].status = 0U;
    adpcm->pending = false;
    return status;
}

/* Whether an enabled channel can still raise an interrupt. */
static bool may_interrupt(const struct pcfx_adpcm *adpcm)
{
    for (unsigned channel = 0U; channel < 2U; ++channel) {
        if ((adpcm->control & (1U << channel)) != 0U &&
            (adpcm->channel[channel].mode &
             (PCFX_ADPCM_END_IRQ | PCFX_ADPCM_MIDDLE_IRQ)) != 0U) {
            return true;
        }
    }
    return false;
}

/* Plays a copy forward. It is only asked while the CPU is halted. */
uint64_t pcfx_adpcm_next_event(const struct pcfx_adpcm *adpcm)
{
    struct pcfx_adpcm ahead = *adpcm;
    uint64_t tick = ahead.tick + ahead.wait;

    for (uint32_t step = 0U;
         step < PCFX_ADPCM_SEARCH_STEPS && may_interrupt(&ahead); ++step) {
        play_step(&ahead);
        if (ahead.pending) {
            return tick_clock(tick);
        }
        tick += period_ticks(&ahead);
    }
    return UINT64_MAX;
}
