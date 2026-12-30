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
#include "aec.h"
#include "agc.h"
#include "audio/wake_agc.h"
#include "ic.h"
#include "ns.h"
#include "vnr_features_api.h"
#include "vnr_inference_api.h"

/* App headers */
#include "app_conf.h"
#include "audio_pipeline.h"
#include "audio_pipeline_dsp.h"
#include "audio/audio_ctrl.h"
#include "audio/dir_hold.h"
#include "audio/frame_pool.h"
#include "audio/stage_stats.h"
#include "audio/vnr_hold.h"

#if appconfAUDIO_PIPELINE_FRAME_ADVANCE != 240
#error This pipeline is only configured for 240 frame advance
#endif

#if ON_TILE(0)
static ic_stage_ctx_t DWORD_ALIGNED ic_stage_state = {};
static vnr_pred_stage_ctx_t DWORD_ALIGNED vnr_pred_stage_state = {};
static ns_stage_ctx_t DWORD_ALIGNED ns_stage_state = {};
static agc_stage_ctx_t DWORD_ALIGNED agc_stage_state = {};
#if !appconfAUDIO_PIPELINE_SKIP_AGC
static wake_agc_t DWORD_ALIGNED wake_agc_state;
static int wake_agc_on;
#endif
static vnr_hold_t vnr_hold;
#if !appconfAUDIO_PIPELINE_SKIP_IC_AND_VNR
static dir_hold_t dir_hold;
static int dir_hold_on;
#endif

static frame_pool_t frame_pool;

static void *audio_pipeline_input_i(void *input_app_data)
{
    frame_data_t *frame_data = frame_pool_get(&frame_pool);

    size_t bytes_received = 0;
    bytes_received = rtos_intertile_rx_len(
            intertile_ctx,
            appconfAUDIOPIPELINE_PORT,
            portMAX_DELAY);

    xassert(bytes_received == AP_FRAME_TX_BYTES);

    rtos_intertile_rx_data(
            intertile_ctx,
            frame_data,
            bytes_received);

    stage_stats_merge_t1_report(&frame_data->t1_stats);

    return frame_data;
}

/*
 * The right output, by AUDIO_CTRL_T0_CH1_TAP(): AEC+IC+NS (default), AEC+IC
 * or AEC only, levelled by the wake word AGC (AUDIO_CTRL_T0_CH1_AGC()) instead
 * of channel 0's. When the IC or NS stage is skipped (bypass build) this
 * buffer still holds reference channel 1.
 */
static int32_t *ch1_samples(frame_data_t *frame_data)
{
#if !appconfAUDIO_PIPELINE_SKIP_IC_AND_VNR && appconfAUDIO_PIPELINE_STORE_IC_AUDIO
    if (AUDIO_CTRL_T0_CH1_TAP(frame_data->t0_ctrl) == CH1_TAP_IC) {
        return frame_data->aec_reference_audio_samples[0];
    }
#endif
    return frame_data->aec_reference_audio_samples[1];
}

static int audio_pipeline_output_i(frame_data_t *frame_data,
                                   void *output_app_data)
{
    /*
     * left:  AEC+IC+NS+AGC
     * right: the wake word channel, see ch1_samples()
     */
    const int32_t *right = ch1_samples(frame_data);
    audio_pipeline_output(output_app_data,
                          frame_data->samples[0],
                          right,
                          appconfAUDIO_PIPELINE_FRAME_ADVANCE);

    audio_quality_publish_frame(&frame_data->quality);

    frame_pool_put(&frame_pool, frame_data);
    return AUDIO_PIPELINE_DONT_FREE_FRAME;
}

#if !appconfAUDIO_PIPELINE_SKIP_IC_AND_VNR
/*
 * The VNR of the IC output, smoothed as the IC smooths that of its input.
 * fwk_voice's ic_calc_vnr_pred() computed it for the AGC; lib_voice's only
 * does the input.
 */
static void calc_output_vnr_pred(const ic_state_t *ic, vnr_pred_stage_ctx_t *pred)
{
    bfp_s32_t feature_patch;
    int32_t feature_patch_data[VNR_PATCH_WIDTH * VNR_MEL_FILTERS];
    float_s32_t output_vnr;
    vnr_extract_features(&pred->output_feature_state, &feature_patch, feature_patch_data, &ic->Error_bfp[0]);
    vnr_inference(&output_vnr, &feature_patch);
    pred->output_vnr_pred = float_s32_ema(pred->output_vnr_pred, output_vnr, ic->vnr_pred_state.pred_alpha_q30);
}
#endif

static void stage_vnr_and_ic(frame_data_t *frame_data)
{
    const uint32_t start = stage_stats_start();
#if appconfAUDIO_PIPELINE_SKIP_IC_AND_VNR
#else
    if (AUDIO_CTRL_T0_CH1_TAP(frame_data->t0_ctrl) == CH1_TAP_AEC) {
        /* Free on this tile: tile 1 sends no reference unless the NS output is not stored there */
        memcpy(frame_data->aec_reference_audio_samples[1], frame_data->samples[0], appconfAUDIO_PIPELINE_FRAME_ADVANCE * sizeof(int32_t));
    }

    /* Before the IC overwrites the target beam; the VNR that goes with it is known only after */
    const int dir_hold_enabled = AUDIO_CTRL_T0_IC_DIR_HOLD(frame_data->t0_ctrl);
    float target_energy = 0.0f;
    float block_energy = 0.0f;
    if (dir_hold_enabled) {
        target_energy = dir_hold_energy(frame_data->samples[0], appconfAUDIO_PIPELINE_FRAME_ADVANCE);
        block_energy = dir_hold_energy(frame_data->samples[1], appconfAUDIO_PIPELINE_FRAME_ADVANCE);
    }

    /*
     * In place: ic_filter() is done with its y input once it has copied it into
     * the IC state, before it writes the output (checked bit exact on xcore).
     */
    ic_filter(&ic_stage_state.state,
              frame_data->samples[0],
              frame_data->samples[1],
              frame_data->samples[0]);

    /* Updates the smoothed input VNR in the IC state, returns this frame's unsmoothed one */
    float_s32_t input_vnr;
    ic_calc_vnr_pred(&ic_stage_state.state, &input_vnr);
    calc_output_vnr_pred(&ic_stage_state.state, &vnr_pred_stage_state);
    frame_data->vnr_pred = vnr_pred_stage_state.output_vnr_pred;

    /* Tracked either way, so switching the fast hold on starts from the current estimate */
    const float hold_vnr = vnr_hold_update(&vnr_hold, float_s32_to_f32(input_vnr));
    float_s32_t *ic_vnr = &ic_stage_state.state.vnr_pred_state.input_vnr_pred;
    const float_s32_t smoothed_vnr = *ic_vnr;
    if (AUDIO_CTRL_T0_IC_FAST_HOLD(frame_data->t0_ctrl)) {
        const float_s32_t threshold_high =
            ic_stage_state.state.ic_adaption_controller_state.adaption_controller_config.input_vnr_threshold_high;
        /* ic_adapt() reads the VNR from the state: adapt on the held one, keep smoothing the real one */
        *ic_vnr = f32_to_float_s32(vnr_hold_adapt_vnr(hold_vnr,
                                                      float_s32_to_f32(smoothed_vnr),
                                                      float_s32_to_f32(threshold_high)));
    }
    if (dir_hold_enabled) {
        if (!dir_hold_on) {
            dir_hold_init(&dir_hold);
        }
        const float threshold =
            float_s32_to_f32(ic_stage_state.state.ic_adaption_controller_state.adaption_controller_config.input_vnr_threshold);
        if (dir_hold_update(&dir_hold, target_energy, block_energy, float_s32_to_f32(*ic_vnr) >= threshold)) {
            *ic_vnr = f32_to_float_s32(DIR_HOLD_ADAPT_VNR);
        }
    }
    dir_hold_on = dir_hold_enabled;
    ic_adapt(&ic_stage_state.state);
    *ic_vnr = smoothed_vnr;

    /* Intentionally ignoring comms ch from here on out */
#if appconfAUDIO_PIPELINE_STORE_IC_AUDIO    
    memcpy(frame_data->aec_reference_audio_samples[0], frame_data->samples[0], appconfAUDIO_PIPELINE_FRAME_ADVANCE * sizeof(int32_t));   // Store the interference cancelled audio in the first reference channel
#endif
#endif
    stage_stats_end(STAGE_STATS_T0_IC_VNR, start);
}

static void stage_ns(frame_data_t *frame_data)
{
    const uint32_t start = stage_stats_start();
#if appconfAUDIO_PIPELINE_SKIP_NS
#else
    configASSERT(NS_FRAME_ADVANCE == appconfAUDIO_PIPELINE_FRAME_ADVANCE);
    /* ns_api.h: input and output may be the same buffer */
    ns_process_frame(
                &ns_stage_state.state,
                frame_data->samples[0],
                frame_data->samples[0]);
#if appconfAUDIO_PIPELINE_STORE_NS_AUDIO
    if (AUDIO_CTRL_T0_CH1_TAP(frame_data->t0_ctrl) != CH1_TAP_AEC) {
        memcpy(frame_data->aec_reference_audio_samples[1], frame_data->samples[0], appconfAUDIO_PIPELINE_FRAME_ADVANCE * sizeof(int32_t));   // Store NS audio in the second reference channel
    }
#endif
#endif
    stage_stats_end(STAGE_STATS_T0_NS, start);
}

static void stage_agc(frame_data_t *frame_data)
{
    const uint32_t start = stage_stats_start();
#if appconfAUDIO_PIPELINE_SKIP_AGC
#else
    configASSERT(AGC_FRAME_ADVANCE == appconfAUDIO_PIPELINE_FRAME_ADVANCE);

    agc_stage_state.md.vnr_flag = frame_data->vnr_pred;
    agc_stage_state.md.aec_ref_power = frame_data->max_ref_energy;
    agc_stage_state.md.aec_corr_factor = frame_data->aec_corr_factor;
    agc_stage_state.md.ref_active_flag = frame_data->ref_active_flag;

    /* agc_api.h: input and output may be the same buffer */
    agc_process_frame(
            &agc_stage_state.state,
            frame_data->samples[0],
            frame_data->samples[0],
            &agc_stage_state.md);

    if (AUDIO_CTRL_T0_CH1_AGC(frame_data->t0_ctrl)) {
        if (!wake_agc_on) {
            /* from the fixed gain it replaces, not from where it was when switched off */
            wake_agc_init(&wake_agc_state);
            wake_agc_on = 1;
        }
        wake_agc_process(&wake_agc_state, ch1_samples(frame_data), frame_data->vnr_pred);
    } else {
        wake_agc_on = 0;
    }
#endif
    stage_stats_end(STAGE_STATS_T0_AGC, start);
}

static void initialize_pipeline_stages(void)
{
    frame_pool_init(&frame_pool, sizeof(frame_data_t), AP_T0_FRAME_COUNT);

    ic_init(&ic_stage_state.state);
    vnr_hold_init(&vnr_hold, float_s32_to_f32(ic_stage_state.state.vnr_pred_state.input_vnr_pred));
    vnr_feature_state_init(&vnr_pred_stage_state.output_feature_state);
    vnr_pred_stage_state.output_vnr_pred = f32_to_float_s32(IC_INIT_INPUT_VNR_PRED);

    ns_init(&ns_stage_state.state);

    agc_init(&agc_stage_state.state, &AGC_PROFILE_ASR);
    agc_stage_state.md = agc_meta_data_init();
}

void audio_pipeline_init(
    void *input_app_data,
    void *output_app_data)
{
    const int stage_count = 3;
    const pipeline_stage_t stages[] = {
        (pipeline_stage_t)stage_vnr_and_ic,
        (pipeline_stage_t)stage_ns,
        (pipeline_stage_t)stage_agc,
    };

    const configSTACK_DEPTH_TYPE stage_stack_sizes[] = {
        configMINIMAL_STACK_SIZE + RTOS_THREAD_STACK_SIZE(stage_vnr_and_ic) + RTOS_THREAD_STACK_SIZE(audio_pipeline_input_i),
        configMINIMAL_STACK_SIZE + RTOS_THREAD_STACK_SIZE(stage_ns),
        configMINIMAL_STACK_SIZE + RTOS_THREAD_STACK_SIZE(stage_agc) + RTOS_THREAD_STACK_SIZE(audio_pipeline_output_i),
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

#endif /* ON_TILE(0)*/
