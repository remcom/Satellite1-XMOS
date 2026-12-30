// Copyright 2022 XMOS LIMITED.
// This Software is subject to the terms of the XMOS Public Licence: Version 1.

#include <stdint.h>
#include <string.h>
#include <type_traits>
#include <xcore/channel_streaming.h>
#include <xcore/interrupt.h>
#include <platform.h>

#include "mic_array_vanilla.h"
#include "mic_array.h"
#include "mic_array/etc/filters_default.h"


////// Check that all the required config macros have been defined. 

#ifndef MIC_ARRAY_CONFIG_MCLK_FREQ
# error Application must specify the master clock frequency by defining MIC_ARRAY_CONFIG_MCLK_FREQ.
#endif

#ifndef MIC_ARRAY_CONFIG_PDM_FREQ
# error Application must specify the PDM clock frequency by defining MIC_ARRAY_CONFIG_PDM_FREQ.
#endif

#ifndef MIC_ARRAY_CONFIG_MIC_COUNT
# error Application must specify the microphone count by defining MIC_ARRAY_CONFIG_MIC_COUNT.
#endif


////// Provide default values for optional config macros

#ifndef MIC_ARRAY_CONFIG_SAMPLES_PER_FRAME    
# define MIC_ARRAY_CONFIG_SAMPLES_PER_FRAME    (1)
#else
# if ((MIC_ARRAY_CONFIG_SAMPLES_PER_FRAME) < 1)
#  error MIC_ARRAY_CONFIG_SAMPLES_PER_FRAME must be positive.
# endif
#endif

#ifndef MIC_ARRAY_CONFIG_USE_DC_ELIMINATION
# define MIC_ARRAY_CONFIG_USE_DC_ELIMINATION    (1)
#endif

#ifndef MIC_ARRAY_CONFIG_PORT_MCLK
# define MIC_ARRAY_CONFIG_PORT_MCLK   (PORT_MCLK_IN_OUT)
#endif

#ifndef MIC_ARRAY_CONFIG_PORT_PDM_CLK
# define MIC_ARRAY_CONFIG_PORT_PDM_CLK  (PORT_PDM_CLK)
#endif

#ifndef MIC_ARRAY_CONFIG_PORT_PDM_DATA
# define MIC_ARRAY_CONFIG_PORT_PDM_DATA   (PORT_PDM_DATA)
#endif

#ifndef MIC_ARRAY_CONFIG_CLOCK_BLOCK_A          
# define MIC_ARRAY_CONFIG_CLOCK_BLOCK_A   (XS1_CLKBLK_1)
#endif

#ifndef MIC_ARRAY_CONFIG_CLOCK_BLOCK_B
# define MIC_ARRAY_CONFIG_CLOCK_BLOCK_B   (XS1_CLKBLK_2)
#endif

#ifndef MIC_ARRAY_CONFIG_USE_DDR
# define MIC_ARRAY_CONFIG_USE_DDR         ((MIC_ARRAY_CONFIG_MIC_COUNT)==2)
#endif

#ifndef MIC_ARRAY_CONFIG_MIC_INPUT
# define MIC_ARRAY_CONFIG_MIC_INPUT        (MIC_ARRAY_CONFIG_MIC_COUNT)
#endif

#ifndef MIC_ARRAY_CONFIG_INPUT_MAPPING
# define MIC_ARRAY_CONFIG_INPUT_MAPPING {0, 1}
#endif

////// Additional macros derived from others

#define MIC_ARRAY_CONFIG_MCLK_DIVIDER     ((MIC_ARRAY_CONFIG_MCLK_FREQ)       \
                                              /(MIC_ARRAY_CONFIG_PDM_FREQ))
#define MIC_ARRAY_CONFIG_OUT_SAMPLE_RATE    ((MIC_ARRAY_CONFIG_PDM_FREQ)      \
                                              /(STAGE2_DEC_FACTOR))

////// Any Additional correctness checks



////// Allocate needed objects

#if (!(MIC_ARRAY_CONFIG_USE_DDR))
pdm_rx_resources_t pdm_res = PDM_RX_RESOURCES_SDR(
                                MIC_ARRAY_CONFIG_PORT_MCLK,
                                MIC_ARRAY_CONFIG_PORT_PDM_CLK,
                                MIC_ARRAY_CONFIG_PORT_PDM_DATA,
                                MIC_ARRAY_CONFIG_MCLK_FREQ,
                                MIC_ARRAY_CONFIG_PDM_FREQ,
                                MIC_ARRAY_CONFIG_CLOCK_BLOCK_A);
#else
pdm_rx_resources_t pdm_res = PDM_RX_RESOURCES_DDR(
                                MIC_ARRAY_CONFIG_PORT_MCLK,
                                MIC_ARRAY_CONFIG_PORT_PDM_CLK,
                                MIC_ARRAY_CONFIG_PORT_PDM_DATA,
                                MIC_ARRAY_CONFIG_MCLK_FREQ,
                                MIC_ARRAY_CONFIG_PDM_FREQ,
                                MIC_ARRAY_CONFIG_CLOCK_BLOCK_A,
                                MIC_ARRAY_CONFIG_CLOCK_BLOCK_B);
#endif


/*
 * Passes each finished frame to the receiver by pointer, see
 * ma_vanilla_frame_rx(). The channel holds two words, so this does not block
 * the mic array thread unless the receiver is two frames behind.
 */
template <unsigned MIC_COUNT, unsigned SAMPLE_COUNT>
class PointerFrameTransmitter
{
  private:
    chanend_t c_frame_out = 0;

  public:
    void SetChannel(chanend_t c) { this->c_frame_out = c; }
    chanend_t GetChannel() { return this->c_frame_out; }

    /* Returns whether a shutdown was requested, which this does not support */
    bool OutputFrame(int32_t frame[MIC_COUNT][SAMPLE_COUNT])
    {
      asm volatile("" ::: "memory");  /* the frame is written before it is passed on */
      s_chan_out_word(this->c_frame_out, reinterpret_cast<uint32_t>(&frame[0][0]));
      return false;
    }

    void CompleteShutdown() {}
};

/* Two frames: one is filled while the receiver copies the other */
#define FRAME_BUFFERS   2

using TMicArray = mic_array::MicArray<
                        MIC_ARRAY_CONFIG_MIC_COUNT,
                        mic_array::Decimator<MIC_ARRAY_CONFIG_MIC_COUNT>,
                        mic_array::StandardPdmRxService<MIC_ARRAY_CONFIG_MIC_INPUT,
                                                        MIC_ARRAY_CONFIG_MIC_COUNT>,
                        typename std::conditional<MIC_ARRAY_CONFIG_USE_DC_ELIMINATION,
                                                  mic_array::DcoeSampleFilter<MIC_ARRAY_CONFIG_MIC_COUNT>,
                                                  mic_array::NopSampleFilter<MIC_ARRAY_CONFIG_MIC_COUNT>>::type,
                        mic_array::FrameOutputHandler<MIC_ARRAY_CONFIG_MIC_COUNT,
                                                      MIC_ARRAY_CONFIG_SAMPLES_PER_FRAME,
                                                      PointerFrameTransmitter,
                                                      FRAME_BUFFERS>>;

TMicArray mics;

/* Decimator and PDM rx memory, which lib_mic_array leaves to the application */
#define STAGE1_STATE_WORDS  (STAGE1_TAP_COUNT / 32)
static int32_t __attribute__((aligned(8))) stage1_state[MIC_ARRAY_CONFIG_MIC_COUNT][STAGE1_STATE_WORDS];
static int32_t __attribute__((aligned(8))) stage2_state[MIC_ARRAY_CONFIG_MIC_COUNT][STAGE2_TAP_COUNT];
static uint32_t __attribute__((aligned(8))) pdm_out_block[MIC_ARRAY_CONFIG_MIC_COUNT][STAGE2_DEC_FACTOR];
static uint32_t __attribute__((aligned(8))) pdm_in_blocks[2][MIC_ARRAY_CONFIG_MIC_INPUT * STAGE2_DEC_FACTOR];


void ma_vanilla_init()
{
  static const unsigned input_mic_mapping[] = MIC_ARRAY_CONFIG_INPUT_MAPPING;
  _Static_assert(
        (sizeof(input_mic_mapping) / sizeof(unsigned)) == MIC_ARRAY_CONFIG_MIC_COUNT,
        "The number of elements in MIC_ARRAY_CONFIG_INPUT does not match MIC_ARRAY_CONFIG_MIC_COUNT"
  );

  /* lib_mic_array's default 16 kHz filters */
  mic_array_filter_conf_t filters[2] = {};
  filters[0].coef = reinterpret_cast<int32_t *>(stage1_coef);
  filters[0].state = &stage1_state[0][0];
  filters[0].shr = 0;
  filters[0].num_taps = STAGE1_TAP_COUNT;
  filters[0].decimation_factor = STAGE1_DEC_FACTOR;
  filters[0].state_words_per_channel = STAGE1_STATE_WORDS;
  filters[1].coef = stage2_coef;
  filters[1].state = &stage2_state[0][0];
  filters[1].shr = stage2_shr;
  filters[1].num_taps = STAGE2_TAP_COUNT;
  filters[1].decimation_factor = STAGE2_DEC_FACTOR;
  filters[1].state_words_per_channel = STAGE2_TAP_COUNT;

  mic_array_decimator_conf_t decimator_conf = {};
  decimator_conf.filter_conf = filters;
  decimator_conf.num_filter_stages = 2;

  pdm_rx_conf_t pdm_rx_conf = {};
  pdm_rx_conf.pdm_out_block = &pdm_out_block[0][0];
  pdm_rx_conf.pdm_in_double_buf = &pdm_in_blocks[0][0];
  pdm_rx_conf.pdm_out_words_per_channel = STAGE2_DEC_FACTOR;

  mics.Decimator.Init(decimator_conf, STAGE2_DEC_FACTOR);
  mics.PdmRx.Init(pdm_res.p_pdm_mics, pdm_rx_conf);
  mics.PdmRx.MapChannels(input_mic_mapping);
  /* A dropped block shifts the mics against the AEC reference: raise an exception, as before */
  mics.PdmRx.AssertOnDroppedBlock(true);
  mic_array_resources_configure(&pdm_res, MIC_ARRAY_CONFIG_MCLK_DIVIDER);
  mic_array_pdm_clock_start(&pdm_res);
}


void ma_vanilla_task(
    chanend_t c_frames_out)
{
  mics.OutputHandler.FrameTx.SetChannel(c_frames_out);

  mics.PdmRx.InstallISR();
  mics.PdmRx.UnmaskISR();

  mics.ThreadEntry();
}


static const int32_t *frame_in(const chanend_t c_frame_in)
{
  const int32_t *frame = reinterpret_cast<const int32_t *>(s_chan_in_word(c_frame_in));
  asm volatile("" ::: "memory");
  return frame;
}

void ma_vanilla_frame_rx(int32_t frame[], const chanend_t c_frame_in,
                         const unsigned channel_count, const unsigned sample_count)
{
  memcpy(frame, frame_in(c_frame_in), channel_count * sample_count * sizeof(int32_t));
}

void ma_vanilla_frame_rx_transpose(int32_t frame[], const chanend_t c_frame_in,
                                   const unsigned channel_count, const unsigned sample_count)
{
  const int32_t *in = frame_in(c_frame_in);
  for (unsigned ch = 0; ch < channel_count; ch++) {
    for (unsigned smp = 0; smp < sample_count; smp++) {
      frame[smp * channel_count + ch] = in[ch * sample_count + smp];
    }
  }
}
