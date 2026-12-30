// Copyright 2022-2024 XMOS LIMITED.
// This Software is subject to the terms of the XMOS Public Licence: Version 1.

/* STD headers */
#include <string.h>
#include <stdint.h>
#include <xcore/hwtimer.h>

/* FreeRTOS headers */
#include "FreeRTOS.h"
#include "task.h"
#include "timers.h"
#include "queue.h"
#include "stream_buffer.h"

/* Library headers */
#include "generic_pipeline.h"

/* App headers */
#include "app_conf.h"
#include "audio_pipeline.h"
#include "audio_pipeline_dsp.h"
#include "audio/audio_ctrl.h"
#include "audio/doa.h"
#include "audio/echo_gate.h"
#include "audio/frame_pool.h"
#include "audio/mic_frontend.h"
#include "audio/stage_stats.h"

#if appconfAUDIO_PIPELINE_FRAME_ADVANCE != 240
#error This pipeline is only configured for 240 frame advance
#endif

#if appconfAUDIO_PIPELINE_MIC_COUNT != MIC_FRONTEND_MIC_COUNT
#error The mic front end expects MIC_FRONTEND_MIC_COUNT raw mics
#endif

#if appconfAUDIO_PIPELINE_FRAME_ADVANCE != DOA_FRAME_SIZE
#error DOA_FRAME_SIZE must match the pipeline frame advance
#endif

#if appconfAUDIO_PIPELINE_CHANNELS != MIC_HPF_CHANNELS
#error The high-pass filter expects appconfAUDIO_PIPELINE_CHANNELS channels
#endif

#if AEC_MAX_Y_CHANNELS > AUDIO_QUALITY_MAX_AEC_CHANNELS
#error Audio quality payload cannot represent this AEC channel count
#endif

#if AEC_MAX_Y_CHANNELS != appconfAUDIO_PIPELINE_MIC_COUNT
#error The AEC state is sized for all raw mics, the largest AEC mode
#endif

#if MIC_FRONTEND_MIC_COUNT != 2 * MIC_HPF_CHANNELS
#error The raw mics are filtered with two high-pass filters
#endif

#if ON_TILE(1)
/* No initializer: static storage is zeroed anyway, and with one xcc places the AEC state in .data (200 KB more flash image) */
static aec_ctx_t DWORD_ALIGNED aec_state;

static frame_pool_t frame_pool;

/*
 * Tile 1 frame. The raw mics travel with the frame from the capture stage to
 * the AEC stage. In AEC_MODE_RAW_MICS the AEC cancels the echo on them in
 * place before the DOA and the mic front end use them.
 */
typedef struct {
    frame_data_t fd;    /* first: the output function sends it to tile 0 as is */
    int32_t DWORD_ALIGNED mics[appconfAUDIO_PIPELINE_MIC_COUNT][appconfAUDIO_PIPELINE_FRAME_ADVANCE];
    float aec_in_energy;    /* mean square of the raw mics, for the echo gate */
    int playback;           /* the reference is active */
} t1_frame_t;
#define T1_FRAME(frame_data) ((t1_frame_t *)(frame_data))

/* The high-pass filter covers two channels: mic_hpf mics 0-1, mic_hpf_hi mics 2-3 */
static mic_hpf_t mic_hpf;
static mic_hpf_t mic_hpf_hi;
static int mic_hpf_active;
/* Lets the DOA run during playback while the talker dominates the echo cancelled mics */
static echo_gate_t echo_gate;
static mic_frontend_state_t mic_frontend_state;
static doa_state_t doa_state;
/* audio_ctrl_get_wake_count() of the last wake word handed to the front end */
static uint32_t wake_count_seen;
/* The mode the AEC is initialised for; only the AEC stage touches it */
static aec_mode_t aec_mode;


static void *audio_pipeline_input_i(void *input_app_data)
{
    frame_data_t *frame_data = frame_pool_get(&frame_pool);
    /* The samples and the reference are overwritten below and by the front end */
    frame_data->vnr_pred = AGC_META_DATA_NO_VNR;
    frame_data->ref_active_flag = AGC_META_DATA_NO_REF;
    frame_data->aec_corr_factor = (float_s32_t){0, 0};
    frame_data->t0_ctrl = audio_ctrl_get_t0_word();
    memset(&frame_data->quality, 0, sizeof(frame_data->quality));

    audio_pipeline_input(input_app_data,
                         &frame_data->aec_reference_audio_samples[0][0],
                         &T1_FRAME(frame_data)->mics[0][0],
                         appconfAUDIO_PIPELINE_FRAME_ADVANCE);
    frame_data->quality.ref_drops = audio_pipeline_input_reference_drops();

    return frame_data;
}

static int audio_pipeline_output_i(frame_data_t *frame_data,
                                   void *output_app_data)
{
    stage_stats_make_t1_report(&frame_data->t1_stats);

    rtos_intertile_tx(intertile_ctx,
                      appconfAUDIOPIPELINE_PORT,
                      frame_data,
                      AP_FRAME_TX_BYTES);

    frame_pool_put(&frame_pool, frame_data);
    return AUDIO_PIPELINE_DONT_FREE_FRAME;
}

/*
 * One pass over the reference gives both the playback gate for the DOA and
 * the AEC reference power the AGC reads (as aec_calc_max_input_energy()).
 */
static int playback_active(frame_data_t *frame_data)
{
    const float energy = audio_block_energies_s32(&frame_data->aec_reference_audio_samples[0][0],
                                                  appconfAUDIO_PIPELINE_REF_CHANNELS,
                                                  appconfAUDIO_PIPELINE_FRAME_ADVANCE,
                                                  &frame_data->max_ref_energy);
    return energy > AP_PLAYBACK_ENERGY_THRESHOLD;
}

/*
 * Capture stage: the playback state and the high-pass filter on all four
 * mics. Before the AEC in both modes: the AEC is linear, so the filter just
 * becomes part of the echo path, and so are the mic pairs and the beam of the
 * front end, so filtering the raw mics equals filtering the two pipeline
 * channels.
 */
static void stage_capture(frame_data_t *frame_data)
{
    const uint32_t start = stage_stats_start();
    t1_frame_t *t1 = T1_FRAME(frame_data);

    t1->playback = playback_active(frame_data);

    if (audio_ctrl_get_hpf()) {
        if (!mic_hpf_active) {
            mic_hpf_reset(&mic_hpf);
            mic_hpf_reset(&mic_hpf_hi);
            mic_hpf_active = 1;
        }
        mic_hpf_process(&mic_hpf, &t1->mics[0][0], appconfAUDIO_PIPELINE_FRAME_ADVANCE);
        mic_hpf_process(&mic_hpf_hi, &t1->mics[MIC_HPF_CHANNELS][0], appconfAUDIO_PIPELINE_FRAME_ADVANCE);
    } else {
        mic_hpf_active = 0;
    }
    t1->aec_in_energy = audio_mean_square_s32(&t1->mics[0][0],
                                              appconfAUDIO_PIPELINE_MIC_COUNT * appconfAUDIO_PIPELINE_FRAME_ADVANCE);
    stage_stats_end(STAGE_STATS_T1_FRONTEND, start);
}

/*
 * DOA and mic front end: steering, wake word and the reduction of the four
 * mics to the two pipeline channels. doa_skip: the DOA must skip this frame
 * (playback or, after the AEC, residual echo).
 */
static void frontend(frame_data_t *frame_data, int doa_skip)
{
    t1_frame_t *t1 = T1_FRAME(frame_data);
    const mic_mode_t mode = audio_ctrl_get_mic_mode();

    const doa_result_t *doa = doa_process(&doa_state, &t1->mics[0][0], doa_skip);

    mic_frontend_set_steering(&mic_frontend_state,
                              audio_ctrl_get_steer_policy(),
                              audio_ctrl_get_conversation());
    mic_frontend_update(&mic_frontend_state, mode, doa);
    const uint32_t wake_count = audio_ctrl_get_wake_count();
    if (wake_count != wake_count_seen) {
        /* Before the wake sound plays: the DOA results of the wake word are in the history */
        wake_count_seen = wake_count;
        const int located = mic_frontend_wake_word(&mic_frontend_state, mode);
        uint16_t newest_age;
        uint8_t window_results;
        mic_frontend_get_wake_timing(&mic_frontend_state, &newest_age, &window_results);
        audio_ctrl_publish_wake_timing(wake_count, newest_age, window_results, located);
    }
    if (audio_ctrl_get_ic_dir_hold() && mic_frontend_beam_at_wake_word(&mic_frontend_state, mode)) {
        frame_data->t0_ctrl |= AUDIO_CTRL_T0_IC_DIR_HOLD_BIT;
    }
    mic_frontend_process(&mic_frontend_state,
                         mode,
                         &t1->mics[0][0],
                         &frame_data->samples[0][0],
                         appconfAUDIO_PIPELINE_FRAME_ADVANCE);

    uint8_t ch0_mask;
    uint8_t ch1_mask;
    mic_frontend_get_masks(&mic_frontend_state, mode, &ch0_mask, &ch1_mask);
    audio_ctrl_publish(doa, ch0_mask, ch1_mask,
                       mic_frontend_get_beam_azimuth(&mic_frontend_state, mode),
                       mic_frontend_conversation_lapsed(&mic_frontend_state));
}

/*
 * (Re)initialises the AEC for mode. Its filters start from zero, so the echo
 * comes through for the first seconds after a switch, until they converge.
 */
static void aec_mode_apply(aec_mode_t mode)
{
    const unsigned y_channels = (mode == AEC_MODE_RAW_MICS) ? appconfAUDIO_PIPELINE_MIC_COUNT
                                                            : appconfAUDIO_PIPELINE_CHANNELS;
    aec_init(&aec_state.state,
             y_channels,
             AEC_MAX_X_CHANNELS,
             AEC_MAIN_FILTER_PHASES,
             AEC_SHADOW_FILTER_PHASES,
             &tdist);
    /* After the AEC the speaker tail is cancelled too, so the hangover can be short */
    doa_set_playback_hangover(&doa_state, (mode == AEC_MODE_RAW_MICS) ? DOA_AEC_PLAYBACK_HANGOVER_FRAMES
                                                                      : DOA_PLAYBACK_HANGOVER_FRAMES);
    echo_gate_init(&echo_gate);
    aec_mode = mode;
}

/*
 * In place on io (num_y_channels channels): aec_process_frame() copies the
 * mics into the AEC state (in aec_frame_init()) before any output is written.
 * max_ref_energy was set by the capture stage (playback_active()).
 */
static void aec_run(frame_data_t *frame_data, int32_t (*io)[AEC_FRAME_ADVANCE])
{
#if !appconfAUDIO_PIPELINE_SKIP_AEC
    aec_process_frame(
            &aec_state.state,
            io,
            NULL,
            io,
            frame_data->aec_reference_audio_samples,
            &frame_data->ref_active_flag);

    /* Already smoothed by the AEC; conversion to dB happens in the reader. */
    const unsigned channels = aec_state.state.shared_state.num_y_channels;
    frame_data->quality.aec_channels = channels;
    for (unsigned ch = 0; ch < channels; ++ch) {
        frame_data->quality.input_energy[ch] = aec_state.state.shared_state.y_ema_energy[ch];
        frame_data->quality.error_energy[ch] = aec_state.state.main_state.error_ema_energy[ch];
    }
    frame_data->aec_corr_factor = aec_calc_corr_factor(&aec_state.state.main_state, 0);
#else
    (void) frame_data;
    (void) io;
#endif
}

/*
 * AEC stage, with the DOA and mic front end in both modes so that only this
 * task ever touches their state, even while frames of the old and the new
 * mode are in flight around a switch:
 *   AEC_MODE_FRONTEND_FIRST: front end on the raw mics, then the AEC on the
 *     two pipeline channels. The DOA pauses during playback.
 *   AEC_MODE_RAW_MICS: the AEC on all four mics, then the front end on the
 *     echo cancelled mics. During playback the DOA runs on the frames the
 *     echo gate gives the talker (audio/echo_gate.h).
 */
static void stage_aec(frame_data_t *frame_data)
{
    const uint32_t start = stage_stats_start();
    t1_frame_t *t1 = T1_FRAME(frame_data);

    const aec_mode_t mode = audio_ctrl_get_aec_mode();
    if (mode != aec_mode) {
        aec_mode_apply(mode);
    }

    if (aec_mode == AEC_MODE_RAW_MICS) {
        /* On the four raw mics against the mono reference in channel 0 */
        aec_run(frame_data, t1->mics);
        const float out_energy = audio_mean_square_s32(&t1->mics[0][0],
                                                       appconfAUDIO_PIPELINE_MIC_COUNT * appconfAUDIO_PIPELINE_FRAME_ADVANCE);
        frontend(frame_data, echo_gate_update(&echo_gate, t1->playback, t1->aec_in_energy, out_energy));
    } else {
        frontend(frame_data, t1->playback);
        aec_run(frame_data, frame_data->samples);
    }

    /*
     * Mic gain after the AEC: amplifying before it would clip loud echo, which
     * the linear AEC filter cannot cancel.
     */
    mic_apply_gain_q16(&frame_data->samples[0][0],
                       appconfAUDIO_PIPELINE_CHANNELS * appconfAUDIO_PIPELINE_FRAME_ADVANCE,
                       audio_ctrl_get_mic_gain_q16());
    stage_stats_end(STAGE_STATS_T1_AEC, start);
}

static void initialize_pipeline_stages(void)
{
    frame_pool_init(&frame_pool, sizeof(t1_frame_t), AP_T1_FRAME_COUNT);
    mic_frontend_init(&mic_frontend_state);
    audio_ctrl_set_ch1_taps(AP_CH1_TAPS);
    doa_init(&doa_state);
    mic_hpf_init(&mic_hpf);
    mic_hpf_init(&mic_hpf_hi);
    aec_mode_apply(audio_ctrl_get_aec_mode());
}

void audio_pipeline_init(
    void *input_app_data,
    void *output_app_data)
{
    const int stage_count = 2;
    const pipeline_stage_t stages[] = {
        (pipeline_stage_t)stage_capture,
        (pipeline_stage_t)stage_aec,
    };

    const configSTACK_DEPTH_TYPE stage_stack_sizes[] = {
        configMINIMAL_STACK_SIZE + RTOS_THREAD_STACK_SIZE(stage_capture) + RTOS_THREAD_STACK_SIZE(audio_pipeline_input_i),
        configMINIMAL_STACK_SIZE + RTOS_THREAD_STACK_SIZE(stage_aec) + RTOS_THREAD_STACK_SIZE(audio_pipeline_output_i),
    };

    initialize_pipeline_stages();

    generic_pipeline_init((pipeline_input_t)audio_pipeline_input_i,
                        (pipeline_output_t)audio_pipeline_output_i,
                        input_app_data,
                        output_app_data,
                        stages,
                        (const size_t*) stage_stack_sizes,
                        appconfAUDIO_PIPELINE_TASK_PRIORITY,
                        stage_count);

}
#endif /* ON_TILE(1) */
