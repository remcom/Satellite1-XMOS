// Copyright 2022-2023 XMOS LIMITED.
// This Software is subject to the terms of the XMOS Public Licence: Version 1.

#pragma once

#include "mic_array.h"


C_API_START

/**
 * @brief Initializes the mic array module. (Vanilla API only)
 * 
 * Initializes the contexts for the decimator thread and configures
 * the clocks and ports for PDM reception.
 * 
 * After calling this, the PDM clock is active and signaling, but the PDM rx
 * service (ISR) has not yet been activated, so received PDM samples are
 * ignored. The real-time condition is not yet active.
 * 
 * @param pdm_res   Hardware resources required by the mic array module.
 */
MA_C_API
void ma_vanilla_init();


/**
 * @brief Entry point for decimator thread and PDM rx. (Vanilla API only)
 * 
 * This function sets up and activates the PDM rx service in ISR mode, and then
 * immediately begins executing the decimator.
 * 
 * After calling this the real-time condition is active, meaning there must be
 * another thread waiting to pull frames from the other end of `c_frames_out`
 * as they become available.
 * 
 * @param c_frames_out  (Non-streaming) Channel over which to send processed
 *                      frames of audio.
 */
MA_C_API
void ma_vanilla_task(chanend_t c_frames_out);


/**
 * @brief Receive a frame from ma_vanilla_task(), shape (channel, sample).
 *
 * The mic array thread passes a pointer to a finished frame, and the frame is
 * copied out of its memory here. That buffer is written again one frame
 * period (15 ms) later. The receiver must be on the same tile.
 *
 * lib_mic_array's own ma_frame_tx() sends every sample through the channel,
 * which holds up the mic array thread for 32..52 us per frame of 4 x 240
 * samples (xsim). Together with the decimation that can exceed the 62.5 us
 * the PDM interrupt waits before it drops a block (since lib_mic_array 6.0.0,
 * where its deadlock fix cut the slack from two blocks to one).
 */
MA_C_API
void ma_vanilla_frame_rx(int32_t frame[], const chanend_t c_frame_in,
                         const unsigned channel_count, const unsigned sample_count);

/** As ma_vanilla_frame_rx(), shape (sample, channel). */
MA_C_API
void ma_vanilla_frame_rx_transpose(int32_t frame[], const chanend_t c_frame_in,
                                   const unsigned channel_count, const unsigned sample_count);

/*
 * fwk_rtos' rtos_mic_array.c calls lib_mic_array's receive functions; it
 * includes this header (through rtos_mic_array.h) after mic_array.h, so these
 * point it at the ones that match ma_vanilla_task().
 */
#define ma_frame_rx             ma_vanilla_frame_rx
#define ma_frame_rx_transpose   ma_vanilla_frame_rx_transpose

    
C_API_END
