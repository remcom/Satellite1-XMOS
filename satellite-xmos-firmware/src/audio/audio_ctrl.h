#pragma once

#include <stdint.h>

#include "audio/doa.h"
#include "audio/mic_frontend.h"

/*
 * Runtime audio settings and the latest DOA result, shared between the audio
 * pipeline, the audio servicer and the LED ring on the mic array tile.
 * Every value is a single aligned word, so readers need no lock.
 */

#define AUDIO_CTRL_MIC_GAIN_DB_MAX  30

/* Signal on the right (channel 1) output; the left one is always AEC+IC+NS+AGC */
typedef enum {
    CH1_TAP_NS  = 0,    /* AEC+IC+NS */
    CH1_TAP_IC  = 1,    /* AEC+IC, before the NS */
    CH1_TAP_AEC = 2,    /* AEC only: the target beam or mic after the echo canceller */
    CH1_TAP_COUNT
} ch1_tap_t;

/*
 * Settings tile 0 needs, sent along with every frame (frame_data_t.t0_ctrl)
 * since they are set on this tile.
 */
#define AUDIO_CTRL_T0_CH1_TAP(word)     ((ch1_tap_t)((word) & 0xFF))
#define AUDIO_CTRL_T0_IC_FAST_HOLD(word) (((word) >> 8) & 1)
#define AUDIO_CTRL_T0_CH1_AGC(word)     (((word) >> 9) & 1)
/* Set by the mic front end, frame by frame: the direction hold is on and the beam points at a wake word */
#define AUDIO_CTRL_T0_IC_DIR_HOLD_BIT   (1u << 10)
#define AUDIO_CTRL_T0_IC_DIR_HOLD(word) (((word) >> 10) & 1)

/* What the mono AEC reference is mixed from; must match what the speaker plays */
typedef enum {
    REF_MIX_DOWNMIX = 0,    /* (L+R)/2: the TAS2780 "Mono (Left + Right)" default */
    REF_MIX_LEFT    = 1,
    REF_MIX_RIGHT   = 2,
    REF_MIX_COUNT
} ref_mix_t;

/*
 * The channels the AEC cancels echo on. Switching re-initialises the AEC, so
 * the echo comes through for the first seconds until its filters converge.
 */
typedef enum {
    AEC_MODE_FRONTEND_FIRST = 0,    /* the mic front end first, then the AEC on its two channels */
    AEC_MODE_RAW_MICS       = 1,    /* the AEC on all four mics, then the mic front end */
    AEC_MODE_COUNT
} aec_mode_t;

/** Also sets the defaults of the settings below (see the audio servicer commands). */
void audio_ctrl_init(unsigned mic_gain_db, mic_mode_t mic_mode);

/** \return 0 on success, -1 if gain_db exceeds AUDIO_CTRL_MIC_GAIN_DB_MAX */
int audio_ctrl_set_mic_gain_db(unsigned gain_db);
unsigned audio_ctrl_get_mic_gain_db(void);
int32_t audio_ctrl_get_mic_gain_q16(void);

/** \return 0 on success, -1 for an unknown mode */
int audio_ctrl_set_mic_mode(unsigned mode);
mic_mode_t audio_ctrl_get_mic_mode(void);

/** \return 0 on success, -1 for an unknown tap */
int audio_ctrl_set_ch1_tap(unsigned tap);
/**
 * Limits audio_ctrl_set_ch1_tap() to the taps the pipeline of this build can
 * produce, a bit per ch1_tap_t; CH1_TAP_NS is always allowed. All by default.
 */
void audio_ctrl_set_ch1_taps(uint32_t taps);
ch1_tap_t audio_ctrl_get_ch1_tap(void);

/** Fast attack of the VNR that decides when the IC stops adapting (0 = lib_voice EMA only). */
void audio_ctrl_set_ic_fast_hold(unsigned enable);
unsigned audio_ctrl_get_ic_fast_hold(void);

/** MIC_MODE_BEAM: let the IC adapt on speech from outside the beam (audio/dir_hold.h); off by default. */
void audio_ctrl_set_ic_dir_hold(unsigned enable);
unsigned audio_ctrl_get_ic_dir_hold(void);

/** \return 0 on success, -1 for an unknown mix */
int audio_ctrl_set_ref_mix(unsigned mix);
ref_mix_t audio_ctrl_get_ref_mix(void);

/** tile 0 settings for frame_data_t.t0_ctrl, see AUDIO_CTRL_T0_*() */
uint32_t audio_ctrl_get_t0_word(void);

/** Level control of the wake word channel (audio/wake_agc.h); on by default. */
void audio_ctrl_set_ch1_agc(unsigned enable);
unsigned audio_ctrl_get_ch1_agc(void);

/** \return 0 on success, -1 for an unknown mode */
int audio_ctrl_set_aec_mode(unsigned mode);
aec_mode_t audio_ctrl_get_aec_mode(void);

/** High-pass filter (MIC_HPF_CUTOFF_HZ) on the raw mics before the AEC. */
void audio_ctrl_set_hpf(unsigned enable);
unsigned audio_ctrl_get_hpf(void);

/** \return 0 on success, -1 for an unknown policy */
int audio_ctrl_set_steer_policy(unsigned policy);
steer_policy_t audio_ctrl_get_steer_policy(void);

/**
 * active != 0: a wake word was detected just now and a conversation starts.
 * active == 0: the conversation ended.
 */
void audio_ctrl_wake_event(unsigned active);
/** Number of wake words reported since boot (wraps). */
uint32_t audio_ctrl_get_wake_count(void);
/** The last reported wake event. */
unsigned audio_ctrl_get_conversation(void);
/** 1 while the conversation is active and the front end still holds the steering for it. */
unsigned audio_ctrl_get_conversation_held(void);

/**
 * Called by the pipeline once per frame. lapsed: the conversation hold ran out
 * (mic_frontend_conversation_lapsed()).
 */
void audio_ctrl_publish(const doa_result_t *doa, uint8_t ch0_mask, uint8_t ch1_mask,
                        uint16_t beam_azimuth_deg, int lapsed);

/**
 * Called by the pipeline after it handled wake word wake_count
 * (mic_frontend_get_wake_timing()); located: mic_frontend_wake_word() found a direction.
 */
void audio_ctrl_publish_wake_timing(uint32_t wake_count, uint16_t newest_age_frames,
                                    uint8_t window_results, int located);
/**
 * The last published wake timing. \return 0 if no wake word was handled yet.
 */
int audio_ctrl_get_wake_timing(uint16_t *wake_count, uint16_t *newest_age_frames,
                               uint8_t *window_results, int *located);

/** Latest DOA result. `updated` is always 0: a frame-long flag is too short
 *  for a polling reader, use audio_ctrl_get_doa_update_count() instead. */
doa_result_t audio_ctrl_get_doa(void);
/** Number of new DOA results since boot (wraps). Read it before
 *  audio_ctrl_get_doa() so a changed count is never paired with an older result. */
uint32_t audio_ctrl_get_doa_update_count(void);
void audio_ctrl_get_mic_masks(uint8_t *ch0_mask, uint8_t *ch1_mask);
/** Beam steering in degrees, MIC_FRONTEND_NO_BEAM outside MIC_MODE_BEAM. */
uint16_t audio_ctrl_get_beam_azimuth(void);
