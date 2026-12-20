#include "pcfx_machine.h"

#include "authored_track.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GUEST_BUDGET 50000U
#define NEUTRAL_PALETTE UINT16_C(0x0088)
#define PRESSED_PALETTE UINT16_C(0x1f88)
#define MUTATED_PALETTE UINT16_C(0x0188)
#define EXPECTED_PALETTE_PIXEL UINT32_C(0xff000000)
#define PRESSED_PALETTE_PIXEL UINT32_C(0xff1f1f1f)
#define MUTATED_PALETTE_PIXEL UINT32_C(0xff010101)
#define RELEASED_PCM INT16_C(-8192)
#define PRESSED_PCM INT16_C(7680)
#define SQUARE_WAVE_TOGGLE_FRAME 256U
#define FRAME_PIXELS (PCFX_DIAG_FRAME_WIDTH * PCFX_DIAG_FRAME_HEIGHT)

static unsigned test_number;
static unsigned failures;
static bool quiet;

static void report_test(const char *name, bool passed, const char *detail)
{
    ++test_number;
    if (!quiet || !passed) {
        printf("%s %u - %s\n", passed ? "ok" : "not ok", test_number,
               name);
        if (!passed && detail != NULL) {
            printf("# %s\n", detail);
        }
    }
    if (!passed) {
        ++failures;
    }
}

static bool run_to_completion(struct pcfx_diagnostic *diagnostic)
{
    return pcfx_diagnostic_advance(diagnostic, 0U, GUEST_BUDGET) ==
           PCFX_DIAG_GUEST_COMPLETE;
}

static bool run_scan(struct pcfx_diagnostic *diagnostic,
                     uint32_t pad_mask,
                     struct pcfx_diag_snapshot *snapshot)
{
    enum pcfx_diag_state state = pcfx_diagnostic_advance(
        diagnostic, pad_mask, 1000U);
    return state == PCFX_DIAG_GUEST_COMPLETE &&
           pcfx_diagnostic_snapshot(diagnostic, snapshot);
}

static bool valid_snapshot(const struct pcfx_diagnostic *diagnostic,
                           struct pcfx_diag_snapshot *snapshot);

/* The diagnostic's frame span is borrowed; copy it out before the next
 * advance invalidates it, so the comparison sees the state it belongs to. */
static bool copy_frame(const struct pcfx_diag_snapshot *snapshot,
                       uint32_t *frame)
{
    if (snapshot->xrgb8888 == NULL ||
        snapshot->pixel_count != FRAME_PIXELS) {
        return false;
    }
    memcpy(frame, snapshot->xrgb8888, FRAME_PIXELS * sizeof(frame[0]));
    return true;
}

/* The diagnostic's PCM span is borrowed; copy it out before the next advance
 * invalidates it. */
static bool copy_pcm(const struct pcfx_diag_snapshot *snapshot, int16_t *pcm)
{
    if (snapshot->pcm_stereo == NULL ||
        snapshot->pcm_frames != PCFX_DIAG_PCM_FRAMES) {
        return false;
    }
    memcpy(pcm, snapshot->pcm_stereo,
           PCFX_DIAG_PCM_FRAMES * 2U * sizeof(pcm[0]));
    return true;
}

/* Every pixel must match: a first-pixel or first-row check is not a pin. */
static bool frame_matches(const uint32_t *frame, uint32_t expected)
{
    size_t index;
    for (index = 0U; index < FRAME_PIXELS; ++index) {
        if (frame[index] != expected) {
            return false;
        }
    }
    return true;
}

static bool check_irq_ack_boundary(struct pcfx_diagnostic *diagnostic)
{
    struct pcfx_diag_snapshot snapshot;
    bool irq_seen = false;
    bool previous_irq_asserted = false;
    uint32_t work = 0U;

    if (!valid_snapshot(diagnostic, &snapshot)) {
        return false;
    }
    while (work < GUEST_BUDGET) {
        uint32_t budget = snapshot.guest_sector_bytes < 2040U ? 8U : 1U;
        enum pcfx_diag_state state =
            pcfx_diagnostic_advance(diagnostic, 0U, budget);
        work += budget;
        if (state == PCFX_DIAG_GUEST_STOPPED ||
            state == PCFX_DIAG_NOT_READY ||
            !valid_snapshot(diagnostic, &snapshot)) {
            return false;
        }
        if (snapshot.irq_acknowledgements == 1U) {
            return irq_seen && previous_irq_asserted &&
                   !snapshot.irq_asserted &&
                   snapshot.irq_cleared_by_register_ack;
        }
        if (snapshot.irq_acknowledgements != 0U) {
            return false;
        }
        if (snapshot.irq_asserted) {
            irq_seen = true;
            previous_irq_asserted = true;
        } else if (irq_seen) {
            return false;
        }
        if (state == PCFX_DIAG_GUEST_COMPLETE) {
            return false;
        }
    }
    return false;
}

static bool valid_snapshot(const struct pcfx_diagnostic *diagnostic,
                           struct pcfx_diag_snapshot *snapshot)
{
    return pcfx_diagnostic_snapshot(diagnostic, snapshot);
}

static bool check_first_data_and_ack_boundary(
    struct pcfx_diagnostic *diagnostic)
{
    struct pcfx_diag_snapshot snapshot;
    enum pcfx_diag_state state;
    uint32_t step;
    uint32_t rises_before;
    uint32_t falls_before;

    for (step = 0U; step < 128U; ++step) {
        state = pcfx_diagnostic_advance(diagnostic, 0U, 1U);
        if (state != PCFX_DIAG_BUDGET_EXHAUSTED ||
            !valid_snapshot(diagnostic, &snapshot)) {
            return false;
        }
        if (snapshot.command_accepted_guest_work != 0U) {
            break;
        }
    }
    if (step == 128U || snapshot.phase != PCFX_DIAG_PHASE_COMMAND ||
        snapshot.data_delay_remaining != PCFX_DIAG_FIRST_DATA_DELAY ||
        snapshot.req || snapshot.guest_sector_bytes != 0U ||
        snapshot.acknowledged_sector_bytes != 0U) {
        return false;
    }

    state = pcfx_diagnostic_advance(diagnostic, 0U,
                                    PCFX_DIAG_FIRST_DATA_DELAY - 1U);
    if (state != PCFX_DIAG_BUDGET_EXHAUSTED ||
        !valid_snapshot(diagnostic, &snapshot) ||
        snapshot.phase != PCFX_DIAG_PHASE_COMMAND || snapshot.req ||
        snapshot.data_delay_remaining != 1U ||
        snapshot.guest_sector_bytes != 0U ||
        snapshot.acknowledged_sector_bytes != 0U) {
        return false;
    }
    state = pcfx_diagnostic_advance(diagnostic, 0U, 1U);
    if (state != PCFX_DIAG_BUDGET_EXHAUSTED ||
        !valid_snapshot(diagnostic, &snapshot) ||
        snapshot.phase != PCFX_DIAG_PHASE_DATA_IN || !snapshot.req ||
        snapshot.data_delay_remaining != 0U ||
        snapshot.first_data_guest_work -
                snapshot.command_accepted_guest_work !=
            PCFX_DIAG_FIRST_DATA_DELAY ||
        snapshot.guest_sector_bytes != 0U ||
        snapshot.acknowledged_sector_bytes != 0U) {
        return false;
    }

    state = pcfx_diagnostic_advance(diagnostic, 0U, 3U);
    if (state != PCFX_DIAG_BUDGET_EXHAUSTED ||
        !valid_snapshot(diagnostic, &snapshot) ||
        snapshot.guest_sector_bytes != 0U ||
        snapshot.acknowledged_sector_bytes != 0U || !snapshot.req) {
        return false;
    }
    state = pcfx_diagnostic_advance(diagnostic, 0U, 3U);
    if (state != PCFX_DIAG_BUDGET_EXHAUSTED ||
        !valid_snapshot(diagnostic, &snapshot) ||
        snapshot.guest_sector_bytes != 1U ||
        snapshot.acknowledged_sector_bytes != 0U || !snapshot.req) {
        return false;
    }
    rises_before = snapshot.acknowledge_rises;
    falls_before = snapshot.acknowledge_falls;
    state = pcfx_diagnostic_advance(diagnostic, 0U, 4U);
    if (state != PCFX_DIAG_BUDGET_EXHAUSTED ||
        !valid_snapshot(diagnostic, &snapshot) || snapshot.req ||
        snapshot.acknowledge_rises != rises_before + 1U ||
        snapshot.acknowledge_falls != falls_before ||
        snapshot.acknowledged_sector_bytes != 0U) {
        return false;
    }
    state = pcfx_diagnostic_advance(diagnostic, 0U, 2U);
    return state == PCFX_DIAG_BUDGET_EXHAUSTED &&
           valid_snapshot(diagnostic, &snapshot) && snapshot.req &&
           snapshot.acknowledge_rises == rises_before + 1U &&
           snapshot.acknowledge_falls == falls_before + 1U &&
           snapshot.acknowledged_sector_bytes == 1U;
}

static const char *snapshot_detail(const struct pcfx_diagnostic *diagnostic,
                                   char *buffer,
                                   size_t buffer_size)
{
    struct pcfx_diag_snapshot snapshot;
    if (diagnostic == NULL) {
        (void)snprintf(buffer, buffer_size, "diagnostic creation failed");
        return buffer;
    }
    if (!pcfx_diagnostic_snapshot(diagnostic, &snapshot)) {
        (void)snprintf(buffer, buffer_size, "snapshot failed");
        return buffer;
    }
    (void)snprintf(buffer, buffer_size,
                   "phase=%u stop=%u fault=%u diag=%u work=%" PRIu64
                   " pc=0x%08" PRIx32 " cmd=%u data=%" PRIu32
                   " acked=%" PRIu32 " sum=0x%08" PRIx32
                   " delay=%" PRIu32 " first=%" PRIu64
                   " scans=%" PRIu32 " video=0x%04x audio=%d"
                   " insn=0x%04x bad=0x%08" PRIx32,
                   (unsigned)snapshot.phase, snapshot.stopped ? 1U : 0U,
                   (unsigned)snapshot.fault,
                   (unsigned)snapshot.diagnostic_fault, snapshot.guest_work,
                   snapshot.pc, snapshot.command_byte_count,
                   snapshot.guest_sector_bytes,
                   snapshot.acknowledged_sector_bytes,
                   snapshot.guest_sector_sum, snapshot.data_delay_remaining,
                   snapshot.first_data_guest_work, snapshot.pad_scans,
                   snapshot.palette_entry_zero,
                   snapshot.pcm_stereo[0], snapshot.instruction_word,
                   snapshot.fault_address);
    return buffer;
}

static void test_authored_data_and_av(void)
{
    uint8_t track[AUTHORED_TRACK_SIZE];
    struct pcfx_diagnostic *diagnostic =
        pcfx_diagnostic_create(PCFX_DIAG_GUEST_READ6);
    struct pcfx_diag_snapshot completed;
    struct pcfx_diag_snapshot released;
    struct pcfx_diag_snapshot pressed;
    struct pcfx_diag_snapshot released_again;
    uint32_t released_pixel = 0U;
    uint32_t pressed_pixel = 0U;
    uint32_t released_again_pixel = 0U;
    uint32_t released_frame[FRAME_PIXELS];
    uint32_t pressed_frame[FRAME_PIXELS];
    uint32_t released_again_frame[FRAME_PIXELS];
    uint32_t mutated_frame[FRAME_PIXELS];
    bool frames_copied = false;
    bool frame_pin = false;
    bool mutation_control = false;
    int16_t released_sample = 0;
    int16_t released_toggle_sample = 0;
    int16_t pressed_sample = 0;
    int16_t pressed_toggle_sample = 0;
    int16_t released_again_sample = 0;
    int16_t released_again_toggle_sample = 0;
    int16_t released_right_sample = 0;
    int16_t pressed_right_sample = 0;
    int16_t released_again_right_sample = 0;
    bool irq_ack_boundary = false;
    char detail[320];
    bool passed = diagnostic != NULL;
    if (passed) {
        authored_track_build(track);
        passed = pcfx_diagnostic_load_track(diagnostic, track, sizeof(track));
    }
    if (passed) {
        /* The instance must own the admitted bytes. */
        track[AUTHORED_SECTOR_SIZE + 73U] = 0U;
        passed = pcfx_diagnostic_reset(diagnostic) &&
                 check_first_data_and_ack_boundary(diagnostic);
    }
    if (passed) {
        irq_ack_boundary = check_irq_ack_boundary(diagnostic);
        passed = irq_ack_boundary && run_to_completion(diagnostic) &&
                 valid_snapshot(diagnostic, &completed);
    }
    report_test("KING mode acknowledgement deasserts IRQ line",
                irq_ack_boundary,
                irq_ack_boundary ? NULL
                                 : snapshot_detail(diagnostic, detail,
                                                   sizeof(detail)));
    if (passed) {
        passed = completed.phase == PCFX_DIAG_PHASE_COMPLETE &&
                 !completed.stopped && completed.guest_sector_bytes == 2048U &&
                 completed.acknowledged_sector_bytes == 2048U &&
                 completed.guest_sector_sum == UINT32_C(0x011d) &&
                 completed.guest_completion_marker == UINT32_C(0x50465821) &&
                 completed.command_byte_count == 6U &&
                 completed.command_bytes[0] == UINT16_C(0x08) &&
                 completed.command_bytes[1] == UINT16_C(0x00) &&
                 completed.command_bytes[2] == UINT16_C(0x00) &&
                 completed.command_bytes[3] == UINT16_C(0x01) &&
                 completed.command_bytes[4] == UINT16_C(0x01) &&
                 completed.command_bytes[5] == UINT16_C(0x00) &&
                 completed.command_accepted_guest_work != 0U &&
                 completed.first_data_guest_work -
                         completed.command_accepted_guest_work ==
                     PCFX_DIAG_FIRST_DATA_DELAY &&
                 completed.completion_status == 0U &&
                 completed.completion_message == 0U && completed.req == false &&
                 !completed.irq_asserted &&
                 completed.phase_order_count == 6U &&
                 completed.phase_order[0] == PCFX_DIAG_PHASE_IDLE &&
                 completed.phase_order[1] == PCFX_DIAG_PHASE_COMMAND &&
                 completed.phase_order[2] == PCFX_DIAG_PHASE_DATA_IN &&
                 completed.phase_order[3] == PCFX_DIAG_PHASE_STATUS &&
                 completed.phase_order[4] == PCFX_DIAG_PHASE_MESSAGE &&
                 completed.phase_order[5] == PCFX_DIAG_PHASE_COMPLETE &&
                 completed.irq_assertions == 1U &&
                 completed.irq_acknowledgements == 1U &&
                 completed.irq_clear_during_data &&
                 completed.irq_asserted_for_status &&
                 completed.irq_cleared_by_register_ack &&
                 completed.invalid_handshakes == 0U &&
                 completed.acknowledge_rises == completed.acknowledge_falls;
    }
    if (passed) {
        passed = run_scan(diagnostic, 0U, &released) &&
                 copy_frame(&released, released_frame);
        if (passed) {
            released_pixel = released.xrgb8888[0];
            released_sample = released.pcm_stereo[0];
            released_right_sample = released.pcm_stereo[1];
            released_toggle_sample =
                released.pcm_stereo[2U * SQUARE_WAVE_TOGGLE_FRAME];
        }
        if (passed) {
            passed = run_scan(diagnostic, UINT32_C(0x001f), &pressed) &&
                     copy_frame(&pressed, pressed_frame);
        }
        if (passed) {
            pressed_pixel = pressed.xrgb8888[0];
            pressed_sample = pressed.pcm_stereo[0];
            pressed_right_sample = pressed.pcm_stereo[1];
            pressed_toggle_sample =
                pressed.pcm_stereo[2U * SQUARE_WAVE_TOGGLE_FRAME];
        }
        if (passed) {
            passed = run_scan(diagnostic, 0U, &released_again) &&
                     copy_frame(&released_again, released_again_frame);
        }
        if (passed) {
            released_again_pixel = released_again.xrgb8888[0];
            released_again_sample = released_again.pcm_stereo[0];
            released_again_right_sample = released_again.pcm_stereo[1];
            released_again_toggle_sample =
                released_again.pcm_stereo[2U * SQUARE_WAVE_TOGGLE_FRAME];
        }
        frames_copied = passed;
    }
    if (passed) {
        passed = released.pad_scans == 1U && pressed.pad_scans == 2U &&
                 released_again.pad_scans == 3U &&
                 released.pad_low[0] == 0U &&
                 pressed.pad_low[1] == UINT16_C(0x001f) &&
                 released_again.pad_low[2] == 0U &&
                 released.pad_high[0] == UINT16_C(0xf000) &&
                 pressed.pad_high[1] == UINT16_C(0xf000) &&
                 released_again.pad_high[2] == UINT16_C(0xf000) &&
                 released_again.pad_status_acknowledgements == 3U &&
                 released.palette_entry_zero == NEUTRAL_PALETTE &&
                 pressed.palette_entry_zero == PRESSED_PALETTE &&
                 released_again.palette_entry_zero == NEUTRAL_PALETTE &&
                 released.frame_width == PCFX_DIAG_FRAME_WIDTH &&
                 released.frame_height == PCFX_DIAG_FRAME_HEIGHT &&
                 released.pixel_count ==
                     PCFX_DIAG_FRAME_WIDTH * PCFX_DIAG_FRAME_HEIGHT &&
                 released.pcm_rate == PCFX_DIAG_PCM_RATE &&
                 released.pcm_frames == PCFX_DIAG_PCM_FRAMES &&
                 pressed.pcm_frames == PCFX_DIAG_PCM_FRAMES &&
                 released_again.pcm_frames == PCFX_DIAG_PCM_FRAMES &&
                 released_pixel == EXPECTED_PALETTE_PIXEL &&
                 pressed_pixel == PRESSED_PALETTE_PIXEL &&
                 released_again_pixel == EXPECTED_PALETTE_PIXEL &&
                 released.psg_frequency == UINT16_C(128) &&
                 pressed.psg_frequency == UINT16_C(159) &&
                 released_again.psg_frequency == UINT16_C(128) &&
                 released.psg_waveform_first_sample == 0U &&
                 pressed.psg_waveform_first_sample == 0U &&
                 released_again.psg_waveform_first_sample == 0U &&
                 released_sample == RELEASED_PCM &&
                 released_right_sample == RELEASED_PCM &&
                 pressed_sample == PRESSED_PCM &&
                 pressed_right_sample == PRESSED_PCM &&
                 released_toggle_sample == PRESSED_PCM &&
                 pressed_toggle_sample == RELEASED_PCM &&
                 released_again_sample == PRESSED_PCM &&
                 released_again_right_sample == PRESSED_PCM &&
                 released_again_toggle_sample == RELEASED_PCM;
    }
    report_test("guest reads authored sector and drives independent pad A/V",
                passed, passed ? NULL : snapshot_detail(diagnostic, detail,
                                                       sizeof(detail)));

    if (frames_copied) {
        frame_pin = frame_matches(released_frame, EXPECTED_PALETTE_PIXEL) &&
                    frame_matches(pressed_frame, PRESSED_PALETTE_PIXEL) &&
                    frame_matches(released_again_frame,
                                  EXPECTED_PALETTE_PIXEL);
    }
    report_test("all 768 diagnostic pixels are pinned at three pad states",
                frame_pin,
                frame_pin ? NULL
                          : "a pixel differs from the expected authored frame");

    if (frame_pin) {
        memcpy(mutated_frame, released_frame, sizeof(mutated_frame));
        mutated_frame[FRAME_PIXELS / 2U] = MUTATED_PALETTE_PIXEL;
        mutation_control =
            !frame_matches(mutated_frame, EXPECTED_PALETTE_PIXEL);
    }
    report_test("a single mutated pixel fails the full-frame comparison",
                mutation_control,
                mutation_control ? NULL
                                 : "the full-frame check passed vacuously");

    if (passed) {
        struct pcfx_diag_snapshot replay;
        uint32_t replay_pixel;
        int16_t replay_sample;
        int16_t replay_toggle_sample;
        passed = pcfx_diagnostic_reset(diagnostic) &&
                 run_to_completion(diagnostic) &&
                 run_scan(diagnostic, 0U, &replay);
        replay_pixel = passed ? replay.xrgb8888[0] : 0U;
        replay_sample = passed ? replay.pcm_stereo[0] : 0;
        replay_toggle_sample =
            passed ? replay.pcm_stereo[2U * SQUARE_WAVE_TOGGLE_FRAME] : 0;
        passed = passed && replay.guest_sector_sum == UINT32_C(0x011d) &&
                 replay.pad_scans == 1U && replay_pixel == released_pixel &&
                 replay_sample == released_sample &&
                 replay_toggle_sample == released_toggle_sample;
    }
    report_test("reset replays guest and output deterministically", passed,
                passed ? NULL : snapshot_detail(diagnostic, detail,
                                               sizeof(detail)));
    pcfx_diagnostic_destroy(diagnostic);
}

/* A mapped low-byte mask changes the frame only while held; two no-input runs
 * are byte-identical; a high mapped bit reaches the guest without changing the
 * frame. */
static void test_mapped_pad_states(void)
{
    uint8_t track[AUTHORED_TRACK_SIZE];
    struct pcfx_diagnostic *diagnostic =
        pcfx_diagnostic_create(PCFX_DIAG_GUEST_READ6);
    struct pcfx_diag_snapshot released;
    struct pcfx_diag_snapshot pressed;
    struct pcfx_diag_snapshot released_again;
    struct pcfx_diag_snapshot cold;
    struct pcfx_diag_snapshot high;
    uint32_t released_frame[FRAME_PIXELS];
    uint32_t pressed_frame[FRAME_PIXELS];
    uint32_t released_again_frame[FRAME_PIXELS];
    uint32_t cold_frame[FRAME_PIXELS];
    uint32_t mutated_frame[FRAME_PIXELS];
    int16_t released_pcm[PCFX_DIAG_PCM_FRAMES * 2U];
    int16_t pressed_pcm[PCFX_DIAG_PCM_FRAMES * 2U];
    int16_t released_again_pcm[PCFX_DIAG_PCM_FRAMES * 2U];
    int16_t cold_pcm[PCFX_DIAG_PCM_FRAMES * 2U];
    bool frames_copied = false;
    bool frame_pin = false;
    bool mutation_control = false;
    bool no_input_identical = false;
    char detail[320];
    bool passed = diagnostic != NULL;

    if (passed) {
        authored_track_build(track);
        passed = pcfx_diagnostic_load_track(diagnostic, track, sizeof(track));
    }
    if (passed) {
        passed = pcfx_diagnostic_reset(diagnostic) &&
                 run_to_completion(diagnostic);
    }
    if (passed) {
        passed = run_scan(diagnostic, 0U, &released) &&
                 copy_frame(&released, released_frame) &&
                 copy_pcm(&released, released_pcm);
    }
    if (passed) {
        passed = run_scan(diagnostic, UINT32_C(0x0010), &pressed) &&
                 copy_frame(&pressed, pressed_frame) &&
                 copy_pcm(&pressed, pressed_pcm);
    }
    if (passed) {
        passed = run_scan(diagnostic, 0U, &released_again) &&
                 copy_frame(&released_again, released_again_frame) &&
                 copy_pcm(&released_again, released_again_pcm);
    }
    frames_copied = passed;
    if (passed) {
        passed = released.pad_scans == 1U && pressed.pad_scans == 2U &&
                 released_again.pad_scans == 3U &&
                 released.pad_low[0] == 0U &&
                 pressed.pad_low[1] == UINT16_C(0x0010) &&
                 released_again.pad_low[2] == 0U &&
                 released.pad_high[0] == UINT16_C(0xf000) &&
                 pressed.pad_high[1] == UINT16_C(0xf000) &&
                 released_again.pad_high[2] == UINT16_C(0xf000) &&
                 released.palette_entry_zero == UINT16_C(0x0088) &&
                 pressed.palette_entry_zero == UINT16_C(0x1088) &&
                 released_again.palette_entry_zero == UINT16_C(0x0088) &&
                 released_frame[0] == UINT32_C(0xff000000) &&
                 pressed_frame[0] == UINT32_C(0xff101010) &&
                 released_again_frame[0] == UINT32_C(0xff000000) &&
                 released.psg_frequency == UINT16_C(128) &&
                 pressed.psg_frequency == UINT16_C(144) &&
                 released_again.psg_frequency == UINT16_C(128) &&
                 memcmp(released_pcm, pressed_pcm, sizeof(released_pcm)) != 0;
    }
    if (frames_copied) {
        frame_pin = frame_matches(released_frame, UINT32_C(0xff000000)) &&
                    frame_matches(pressed_frame, UINT32_C(0xff101010)) &&
                    frame_matches(released_again_frame, UINT32_C(0xff000000));
    }
    if (frame_pin) {
        memcpy(mutated_frame, pressed_frame, sizeof(mutated_frame));
        mutated_frame[FRAME_PIXELS / 2U] ^= UINT32_C(1);
        mutation_control = !frame_matches(mutated_frame, UINT32_C(0xff101010));
    }
    report_test("the mapped pad changes the diagnostic frame only when held",
                passed && frame_pin && mutation_control,
                passed && frame_pin && mutation_control
                    ? NULL
                    : snapshot_detail(diagnostic, detail, sizeof(detail)));

    /* A second no-input run from a cold reset must match the first released
     * frame and PCM byte for byte. */
    if (passed) {
        passed = pcfx_diagnostic_reset(diagnostic) &&
                 run_to_completion(diagnostic) &&
                 run_scan(diagnostic, 0U, &cold) &&
                 copy_frame(&cold, cold_frame) && copy_pcm(&cold, cold_pcm);
    }
    if (passed) {
        no_input_identical =
            memcmp(released_frame, cold_frame, sizeof(released_frame)) == 0 &&
            memcmp(released_pcm, cold_pcm, sizeof(released_pcm)) == 0;
    }
    report_test("two no-input diagnostic runs are byte-identical",
                no_input_identical,
                no_input_identical
                    ? NULL
                    : snapshot_detail(diagnostic, detail, sizeof(detail)));

    /* I (0x0800) reaches the guest word but its bit is above the diagnostic's
     * low-byte palette, so the frame stays the neutral backdrop. */
    if (passed) {
        passed = pcfx_diagnostic_reset(diagnostic) &&
                 run_to_completion(diagnostic) &&
                 run_scan(diagnostic, UINT32_C(0x0800), &high);
    }
    if (passed) {
        passed = high.pad_low[0] == UINT16_C(0x0800) &&
                 high.pad_high[0] == UINT16_C(0xf000) &&
                 high.palette_entry_zero == UINT16_C(0x0088) &&
                 high.xrgb8888[0] == UINT32_C(0xff000000);
    }
    report_test("a high mapped bit reaches the guest without changing the frame",
                passed,
                passed ? NULL
                       : snapshot_detail(diagnostic, detail, sizeof(detail)));

    pcfx_diagnostic_destroy(diagnostic);
}

static void test_rejected_replacement_preserves_run(void)
{
    uint8_t track[AUTHORED_TRACK_SIZE];
    uint8_t oversized[AUTHORED_TRACK_SIZE + 1U];
    struct pcfx_diagnostic *diagnostic =
        pcfx_diagnostic_create(PCFX_DIAG_GUEST_READ6);
    struct pcfx_diag_snapshot before;
    struct pcfx_diag_snapshot after;
    char detail[320];
    bool passed = diagnostic != NULL;
    if (passed) {
        authored_track_build(track);
        memcpy(oversized, track, sizeof(track));
        oversized[AUTHORED_TRACK_SIZE] = 0U;
        passed = pcfx_diagnostic_load_track(diagnostic, track, sizeof(track)) &&
                 pcfx_diagnostic_reset(diagnostic) &&
                 pcfx_diagnostic_advance(diagnostic, 0U, 500U) ==
                     PCFX_DIAG_BUDGET_EXHAUSTED &&
                 valid_snapshot(diagnostic, &before);
    }
    if (passed) {
        uint8_t wrong_magic[AUTHORED_TRACK_SIZE];
        memcpy(wrong_magic, track, sizeof(track));
        wrong_magic[0] ^= UINT8_C(0x01);
        passed = !pcfx_diagnostic_load_track(diagnostic, NULL, sizeof(track)) &&
                 !pcfx_diagnostic_load_track(diagnostic, track,
                                            sizeof(track) - 1U) &&
                 !pcfx_diagnostic_load_track(diagnostic, oversized,
                                            sizeof(oversized)) &&
                 !pcfx_diagnostic_load_track(diagnostic, wrong_magic,
                                            sizeof(wrong_magic)) &&
                 valid_snapshot(diagnostic, &after) &&
                 before.guest_work == after.guest_work && before.pc == after.pc &&
                 before.phase == after.phase && run_to_completion(diagnostic) &&
                 valid_snapshot(diagnostic, &after) &&
                 after.guest_sector_sum == UINT32_C(0x011d) &&
                 after.guest_sector_bytes == 2048U;
    }
    report_test("invalid tracks preserve and resume active guest", passed,
                passed ? NULL : snapshot_detail(diagnostic, detail,
                                               sizeof(detail)));
    pcfx_diagnostic_destroy(diagnostic);
}

static void test_admitted_mutation_reaches_guest(void)
{
    uint8_t track[AUTHORED_TRACK_SIZE];
    struct pcfx_diagnostic *diagnostic =
        pcfx_diagnostic_create(PCFX_DIAG_GUEST_READ6);
    struct pcfx_diag_snapshot completed;
    struct pcfx_diag_snapshot scanned;
    char detail[320];
    bool passed = diagnostic != NULL;
    if (passed) {
        authored_track_build(track);
        track[AUTHORED_SECTOR_SIZE + 73U] = UINT8_C(0x59);
        passed = pcfx_diagnostic_load_track(diagnostic, track, sizeof(track)) &&
                 pcfx_diagnostic_reset(diagnostic) &&
                 run_to_completion(diagnostic) &&
                 valid_snapshot(diagnostic, &completed) &&
                 completed.guest_sector_sum == UINT32_C(0x011c) &&
                 completed.guest_sector_bytes == 2048U &&
                 completed.acknowledged_sector_bytes == 2048U &&
                 run_scan(diagnostic, 0U, &scanned) &&
                 scanned.palette_entry_zero == MUTATED_PALETTE &&
                 scanned.xrgb8888[0] == MUTATED_PALETTE_PIXEL;
    }
    report_test("admitted sector mutation changes guest sum and backdrop",
                passed, passed ? NULL : snapshot_detail(diagnostic, detail,
                                                       sizeof(detail)));
    pcfx_diagnostic_destroy(diagnostic);
}

static void test_bad_command_stops_without_sector(void)
{
    uint8_t track[AUTHORED_TRACK_SIZE];
    struct pcfx_diagnostic *diagnostic =
        pcfx_diagnostic_create(PCFX_DIAG_GUEST_BAD_COMMAND);
    struct pcfx_diag_snapshot before;
    struct pcfx_diag_snapshot after;
    char detail[320];
    enum pcfx_diag_state state = PCFX_DIAG_NOT_READY;
    bool passed = diagnostic != NULL;
    if (passed) {
        authored_track_build(track);
        passed = pcfx_diagnostic_load_track(diagnostic, track, sizeof(track)) &&
                 pcfx_diagnostic_reset(diagnostic);
    }
    if (passed) {
        state = pcfx_diagnostic_advance(diagnostic, 0U, GUEST_BUDGET);
        passed = state == PCFX_DIAG_GUEST_STOPPED &&
                 valid_snapshot(diagnostic, &before) && before.stopped &&
                 before.diagnostic_fault == PCFX_DIAG_FAULT_ILLEGAL_IO &&
                 before.phase == PCFX_DIAG_PHASE_FAULT &&
                 before.guest_sector_bytes == 0U &&
                 before.acknowledged_sector_bytes == 0U &&
                 before.guest_work < GUEST_BUDGET;
    }
    if (passed) {
        state = pcfx_diagnostic_advance(diagnostic, 0U, GUEST_BUDGET);
        passed = state == PCFX_DIAG_GUEST_STOPPED &&
                 valid_snapshot(diagnostic, &after) &&
                 after.guest_work == before.guest_work && after.pc == before.pc &&
                 after.fault == before.fault &&
                 after.diagnostic_fault == before.diagnostic_fault &&
                 after.phase == before.phase;
    }
    report_test("unsupported command reaches stable bounded guest stop", passed,
                passed ? NULL : snapshot_detail(diagnostic, detail,
                                               sizeof(detail)));
    pcfx_diagnostic_destroy(diagnostic);
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--quiet") == 0) {
        quiet = true;
    }
    test_authored_data_and_av();
    test_mapped_pad_states();
    test_rejected_replacement_preserves_run();
    test_admitted_mutation_reaches_guest();
    test_bad_command_stops_without_sector();
    if (!quiet || failures != 0U) {
        printf("1..%u\n", test_number);
    }
    /* A run that checked nothing has not passed. */
    return failures == 0U && test_number != 0U ? EXIT_SUCCESS
                                             : EXIT_FAILURE;
}
