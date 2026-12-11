// Copyright 2022-2023 XMOS LIMITED.
// This Software is subject to the terms of the XMOS Public Licence: Version 1.

#ifndef AUDIO_PIPELINE_DSP_H_
#define AUDIO_PIPELINE_DSP_H_

#include <stddef.h>
#include <stdint.h>
#include "FreeRTOS.h"
#include "stream_buffer.h"
#include "app_conf.h"
#include "audio/stage_stats.h"
#include "audio/audio_quality.h"

/* Pipeline config */
#define AP_MAX_Y_CHANNELS (2)
#define AP_MAX_X_CHANNELS (2)
#define AP_FRAME_ADVANCE (240)

/*
 * AEC config: the state is sized for all four raw mics and one (mono)
 * reference, 10 main and 5 shadow filter phases. lib_voice sizes it from the
 * aec_conf.h that generate_schedule() makes for each tile target
 * (satellite1.cmake), which defines AEC_MAX_Y_CHANNELS and the others.
 * aec_init() then runs it on 2 or 4 of them, see aec_mode_t (audio_ctrl.h).
 */

#include "aec.h"
#include "agc.h"
#include "ic.h"
#include "ns.h"
#include "vnr_features_api.h"
#include "vnr_inference_api.h"

_Static_assert(AEC_MAX_Y_CHANNELS == appconfAUDIO_PIPELINE_MIC_COUNT,
               "generate_schedule() in satellite1.cmake must size the AEC for all raw mics");
_Static_assert(AEC_MAX_X_CHANNELS == appconfAUDIO_PIPELINE_AEC_REF_CHANNELS,
               "generate_schedule() in satellite1.cmake must match appconfAUDIO_PIPELINE_AEC_REF_CHANNELS");

/* The AEC task schedule generate_schedule() made for this target (single thread) */
extern aec_task_distribution_t tdist;


/* Frames in flight per tile: one per stage plus the inter-stage queues (depth 2 each) */
#define AP_T1_FRAME_COUNT (2 + 2)
#define AP_T0_FRAME_COUNT (3 + 2 * 2)

/* Reference energy (mean square, full scale = 1.0) above which the speaker counts as playing */
#define AP_PLAYBACK_ENERGY_THRESHOLD (1e-7f)   /* ~-70 dBFS */

typedef struct {
    /* Channels being processed. After the AGC stage samples[0] is the final output. */
    int32_t samples[appconfAUDIO_PIPELINE_CHANNELS][appconfAUDIO_PIPELINE_FRAME_ADVANCE];

    /* Below is additional context needed by other stages on a per frame basis */
    /* Smoothed VNR of the IC output, for the AGC */
    float_s32_t vnr_pred;
    /* aec_process_frame()'s reference active flag, held for HOLD_AEC_LIMIT_SECONDS */
    int32_t ref_active_flag;
    float_s32_t max_ref_energy;
    float_s32_t aec_corr_factor;
    /* Tile 0 settings from audio_ctrl on tile 1, see AUDIO_CTRL_T0_*() */
    uint32_t t0_ctrl;
    /* Tile 1 stage stats, passed on to tile 0 where the stats servicer reads them */
    stage_stats_t1_report_t t1_stats;
    audio_quality_t1_report_t quality;

    /*
     * The speaker reference until the AEC has run. Afterwards reused:
     *   [0] AEC+IC output (appconfAUDIO_PIPELINE_STORE_IC_AUDIO)
     *   [1] AEC+IC+NS output (appconfAUDIO_PIPELINE_STORE_NS_AUDIO), or the
     *       AEC output with CH1_TAP_AEC
     * Last in the frame, so tile 1 can leave it out when tile 0 does not read it.
     */
    int32_t DWORD_ALIGNED aec_reference_audio_samples[appconfAUDIO_PIPELINE_REF_CHANNELS][appconfAUDIO_PIPELINE_FRAME_ADVANCE];
} frame_data_t;

/*
 * Tile 0 outputs aec_reference_audio_samples[1] as its right channel. Only
 * when the NS stage does not overwrite it (the bypass build) is the reference
 * itself needed there; otherwise tile 1 sends the frame without it.
 */
#define AP_FRAME_SENDS_REF  (appconfAUDIO_PIPELINE_SKIP_NS || !appconfAUDIO_PIPELINE_STORE_NS_AUDIO)
/*
 * The ch1_tap_t outputs tile 0 can produce (audio_ctrl_set_ch1_taps()): the IC
 * and AEC taps are written by the IC stage, the IC one only while it is stored.
 */
#define AP_CH1_TAPS  ((1u << CH1_TAP_NS) | \
                      ((!appconfAUDIO_PIPELINE_SKIP_IC_AND_VNR && appconfAUDIO_PIPELINE_STORE_IC_AUDIO) ? (1u << CH1_TAP_IC) : 0) | \
                      (!appconfAUDIO_PIPELINE_SKIP_IC_AND_VNR ? (1u << CH1_TAP_AEC) : 0))
#define AP_FRAME_TX_BYTES   (AP_FRAME_SENDS_REF ? sizeof(frame_data_t) \
                                                : offsetof(frame_data_t, aec_reference_audio_samples))

typedef struct aec_ctx {
    aec_state_t DWORD_ALIGNED state;
} aec_ctx_t;

typedef struct ic_stage_ctx {
    ic_state_t DWORD_ALIGNED state;
} ic_stage_ctx_t;

/*
 * VNR of the IC output, which lib_voice's IC no longer computes: the AGC's
 * VNR input, as fwk_voice's IC provided it.
 */
typedef struct vnr_pred_stage_ctx {
    vnr_feature_state_t output_feature_state;
    float_s32_t output_vnr_pred;
} vnr_pred_stage_ctx_t;

typedef struct ns_stage_ctx {
    ns_state_t DWORD_ALIGNED state;
} ns_stage_ctx_t;

typedef struct agc_stage_ctx {
    agc_meta_data_t md;
    agc_state_t DWORD_ALIGNED state;
} agc_stage_ctx_t;

#endif /* AUDIO_PIPELINE_DSP_H_ */
