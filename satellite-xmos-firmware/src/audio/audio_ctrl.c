#include "audio/audio_ctrl.h"

/*
 * mic_gain_q16/mic_gain_db and mic_mode are separate words, so a frame may run
 * with the new gain and the old mode (or the old q16 and the new dB readback).
 * That lasts at most one frame and is harmless; no lock is taken on purpose.
 */
static volatile uint32_t mic_gain_db;
static volatile int32_t mic_gain_q16;
static volatile uint32_t mic_mode;

static volatile uint32_t ch1_tap;
/* Bit per ch1_tap_t this build's tile 0 pipeline can produce */
static volatile uint32_t ch1_taps;
static volatile uint32_t ic_fast_hold;
static volatile uint32_t ic_dir_hold;
static volatile uint32_t ch1_agc;
static volatile uint32_t ref_mix;
static volatile uint32_t hpf;
static volatile uint32_t aec_mode;
static volatile uint32_t steer_policy;
static volatile uint32_t conversation;
/* Incremented after conversation is set by a wake word */
static volatile uint32_t wake_count;
/* The front end's hold of the conversation ran out (a frame late after a new wake word) */
static volatile uint32_t conversation_lapsed;

/* azimuth[15:0] | confidence[23:16] | valid[24] */
static volatile uint32_t doa_word;
/* Incremented after doa_word whenever the DOA produced a new result */
static volatile uint32_t doa_update_count;
/* newest_age[15:0] | window_results[23:16] | located[24] | handled[25], then wake_count[15:0] */
static volatile uint32_t wake_timing_word;
static volatile uint32_t wake_timing_count;
/* ch0_mask[7:0] | ch1_mask[15:8] | beam_azimuth[31:16] */
static volatile uint32_t frontend_word;

void audio_ctrl_init(unsigned gain_db, mic_mode_t mode)
{
    if (audio_ctrl_set_mic_gain_db(gain_db) != 0) {
        (void) audio_ctrl_set_mic_gain_db(0);
    }
    if (audio_ctrl_set_mic_mode(mode) != 0) {
        (void) audio_ctrl_set_mic_mode(MIC_MODE_PAIR_EW);
    }
    ch1_tap = CH1_TAP_NS;
    ch1_taps = (1u << CH1_TAP_COUNT) - 1;
    ic_fast_hold = 1;
    ic_dir_hold = 0;
    ch1_agc = 1;
    ref_mix = REF_MIX_DOWNMIX;
    hpf = 1;
    aec_mode = AEC_MODE_FRONTEND_FIRST;
    steer_policy = STEER_POLICY_FOLLOW_SPEECH;
    conversation = 0;
    wake_count = 0;
    conversation_lapsed = 0;
    doa_word = 0;
    doa_update_count = 0;
    wake_timing_word = 0;
    wake_timing_count = 0;
    frontend_word = MIC_MASK(MIC_IDX_EAST) | (MIC_MASK(MIC_IDX_WEST) << 8) |
                    ((uint32_t)MIC_FRONTEND_NO_BEAM << 16);
}

int audio_ctrl_set_mic_gain_db(unsigned gain_db)
{
    if (gain_db > AUDIO_CTRL_MIC_GAIN_DB_MAX) {
        return -1;
    }
    mic_gain_q16 = mic_gain_db_to_q16(gain_db);
    mic_gain_db = gain_db;
    return 0;
}

unsigned audio_ctrl_get_mic_gain_db(void)
{
    return mic_gain_db;
}

int32_t audio_ctrl_get_mic_gain_q16(void)
{
    return mic_gain_q16;
}

int audio_ctrl_set_mic_mode(unsigned mode)
{
    if (mode >= MIC_MODE_COUNT) {
        return -1;
    }
    mic_mode = mode;
    return 0;
}

mic_mode_t audio_ctrl_get_mic_mode(void)
{
    return (mic_mode_t) mic_mode;
}

int audio_ctrl_set_ch1_tap(unsigned tap)
{
    if (tap >= CH1_TAP_COUNT || !(ch1_taps & (1u << tap))) {
        return -1;
    }
    ch1_tap = tap;
    return 0;
}

void audio_ctrl_set_ch1_taps(uint32_t taps)
{
    ch1_taps = taps | (1u << CH1_TAP_NS);
    if (!(ch1_taps & (1u << ch1_tap))) {
        ch1_tap = CH1_TAP_NS;
    }
}

ch1_tap_t audio_ctrl_get_ch1_tap(void)
{
    return (ch1_tap_t) ch1_tap;
}

void audio_ctrl_set_ch1_agc(unsigned enable)
{
    ch1_agc = enable ? 1 : 0;
}

unsigned audio_ctrl_get_ch1_agc(void)
{
    return ch1_agc;
}

void audio_ctrl_set_ic_fast_hold(unsigned enable)
{
    ic_fast_hold = enable ? 1 : 0;
}

unsigned audio_ctrl_get_ic_fast_hold(void)
{
    return ic_fast_hold;
}

void audio_ctrl_set_ic_dir_hold(unsigned enable)
{
    ic_dir_hold = enable ? 1 : 0;
}

unsigned audio_ctrl_get_ic_dir_hold(void)
{
    return ic_dir_hold;
}

int audio_ctrl_set_ref_mix(unsigned mix)
{
    if (mix >= REF_MIX_COUNT) {
        return -1;
    }
    ref_mix = mix;
    return 0;
}

ref_mix_t audio_ctrl_get_ref_mix(void)
{
    return (ref_mix_t) ref_mix;
}

uint32_t audio_ctrl_get_t0_word(void)
{
    return (ch1_tap & 0xFF) | (ic_fast_hold << 8) | (ch1_agc << 9);
}

int audio_ctrl_set_aec_mode(unsigned mode)
{
    if (mode >= AEC_MODE_COUNT) {
        return -1;
    }
    aec_mode = mode;
    return 0;
}

aec_mode_t audio_ctrl_get_aec_mode(void)
{
    return (aec_mode_t)aec_mode;
}

void audio_ctrl_set_hpf(unsigned enable)
{
    hpf = enable ? 1 : 0;
}

unsigned audio_ctrl_get_hpf(void)
{
    return hpf;
}

int audio_ctrl_set_steer_policy(unsigned policy)
{
    if (policy >= STEER_POLICY_COUNT) {
        return -1;
    }
    steer_policy = policy;
    return 0;
}

steer_policy_t audio_ctrl_get_steer_policy(void)
{
    return (steer_policy_t) steer_policy;
}

void audio_ctrl_wake_event(unsigned active)
{
    conversation = active ? 1 : 0;
    if (active) {
        /* A new wake word restarts the hold, see mic_frontend_wake_word() */
        conversation_lapsed = 0;
        wake_count = wake_count + 1;
    }
}

uint32_t audio_ctrl_get_wake_count(void)
{
    return wake_count;
}

unsigned audio_ctrl_get_conversation(void)
{
    return conversation;
}

unsigned audio_ctrl_get_conversation_held(void)
{
    return conversation && !conversation_lapsed;
}

void audio_ctrl_publish(const doa_result_t *doa, uint8_t ch0_mask, uint8_t ch1_mask,
                        uint16_t beam_azimuth_deg, int lapsed)
{
    conversation_lapsed = lapsed ? 1 : 0;
    doa_word = (uint32_t)doa->azimuth_deg |
               ((uint32_t)doa->confidence << 16) |
               ((uint32_t)(doa->valid ? 1 : 0) << 24);
    if (doa->updated) {
        doa_update_count = doa_update_count + 1;
    }
    frontend_word = (uint32_t)ch0_mask | ((uint32_t)ch1_mask << 8) |
                    ((uint32_t)beam_azimuth_deg << 16);
}

void audio_ctrl_publish_wake_timing(uint32_t wake_count, uint16_t newest_age_frames,
                                    uint8_t window_results, int located)
{
    /* The count goes last: a reader that sees it change re-reads the word (each wake word has a new count) */
    wake_timing_word = (uint32_t)newest_age_frames | ((uint32_t)window_results << 16) |
                       ((uint32_t)(located ? 1 : 0) << 24) | (1u << 25);
    wake_timing_count = wake_count;
}

int audio_ctrl_get_wake_timing(uint16_t *wake_count, uint16_t *newest_age_frames,
                               uint8_t *window_results, int *located)
{
    uint32_t count;
    uint32_t w;
    do {
        count = wake_timing_count;
        w = wake_timing_word;
    } while (count != wake_timing_count);
    *wake_count = (uint16_t)count;
    *newest_age_frames = (uint16_t)(w & 0xFFFF);
    *window_results = (uint8_t)((w >> 16) & 0xFF);
    *located = (int)((w >> 24) & 1);
    return (int)((w >> 25) & 1);
}

doa_result_t audio_ctrl_get_doa(void)
{
    const uint32_t w = doa_word;
    doa_result_t doa = {
        .azimuth_deg = (uint16_t)(w & 0xFFFF),
        .confidence = (uint8_t)((w >> 16) & 0xFF),
        .valid = (uint8_t)((w >> 24) & 1),
    };
    return doa;
}

uint32_t audio_ctrl_get_doa_update_count(void)
{
    return doa_update_count;
}

void audio_ctrl_get_mic_masks(uint8_t *ch0_mask, uint8_t *ch1_mask)
{
    const uint32_t w = frontend_word;
    *ch0_mask = (uint8_t)(w & 0xFF);
    *ch1_mask = (uint8_t)((w >> 8) & 0xFF);
}

uint16_t audio_ctrl_get_beam_azimuth(void)
{
    return (uint16_t)(frontend_word >> 16);
}
