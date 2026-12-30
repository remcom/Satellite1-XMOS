#pragma once

#include <stdint.h>

// AUDIO_SERVICER_RESID commands
enum e_audio_servicer_cmds
{
  AUDIO_SERVICER_CMD_MIC_GAIN = 0,  // read/write, 1 byte: mic gain in dB (0..30)
  AUDIO_SERVICER_CMD_MIC_MODE,      // read/write, 1 byte: mic_mode_t
  AUDIO_SERVICER_CMD_DOA,           // read, 4 bytes: azimuth LSB, azimuth MSB, confidence, flags
  AUDIO_SERVICER_CMD_MIC_PAIR,      // read, 2 bytes: channel 0 mic mask, channel 1 mic mask
  AUDIO_SERVICER_CMD_BEAM,          // read, 2 bytes: beam azimuth LSB, MSB (0xFFFF: not in beam mode)
  AUDIO_SERVICER_CMD_CH1_TAP,       // read/write, 1 byte: right output channel, ch1_tap_t (0 = AEC+IC+NS, 1 = AEC+IC, 2 = AEC)
  AUDIO_SERVICER_CMD_IC_FAST_HOLD,  // read/write, 1 byte: 1 = IC stops adapting within ~2 frames of speech onset, 0 = lib_voice timing
  AUDIO_SERVICER_CMD_HPF,           // read/write, 1 byte: 1 = 100 Hz high-pass before the AEC, 0 = off
  AUDIO_SERVICER_CMD_STEER_POLICY,  // read/write, 1 byte: steer_policy_t (0 = follow speech, 1 = wake word only, 2 = fixed)
  AUDIO_SERVICER_CMD_WAKE_EVENT,    // read/write, 1 byte: write 1 = wake word detected now, 0 = conversation ended; reads the conversation state
  AUDIO_SERVICER_CMD_REF_MIX,       // read/write, 1 byte: AEC reference, ref_mix_t (0 = (L+R)/2, 1 = left, 2 = right); match the speaker's channel setting
  AUDIO_SERVICER_CMD_WAKE_TIMING,   // read, 8 bytes: how long the last wake word took to be reported, see docs/device-control-spi-protocol.md
  AUDIO_SERVICER_CMD_CH1_AGC,       // read/write, 1 byte: 1 = level the right output channel (wake word) with its own AGC (default), 0 = fixed gain
  AUDIO_SERVICER_CMD_AEC_MODE,      // read/write, 1 byte: aec_mode_t (0 = mic front end, then AEC on 2 channels; 1 = AEC on all 4 mics, then front end)
  AUDIO_SERVICER_CMD_SPEAKER_EQ,    // read/write, SPEAKER_EQ_CONFIG_BYTES: speaker equalizer, see audio/speaker_eq.h
  AUDIO_SERVICER_CMD_SPEAKER_EQ_STATUS, // read, 10 bytes: speaker equalizer state, limiting and processing time, see docs/device-control-spi-protocol.md
  AUDIO_SERVICER_CMD_IC_DIR_HOLD,   // read/write, 1 byte: 1 = in beam mode the IC also adapts on speech from outside the beam (a TV), 0 = off (default)

  NUM_AUDIO_SERVICER_CMDS
};

// AUDIO_SERVICER_CMD_DOA flags
#define AUDIO_SERVICER_DOA_FLAG_VALID    (1 << 0)
#define AUDIO_SERVICER_DOA_FLAG_UPDATED  (1 << 1)  // a new result since the previous DOA read

// AUDIO_SERVICER_CMD_WAKE_TIMING
#define AUDIO_SERVICER_WAKE_TIMING_VERSION        1
#define AUDIO_SERVICER_WAKE_TIMING_BYTES          8
#define AUDIO_SERVICER_WAKE_TIMING_FLAG_HANDLED   (1 << 0)  // a wake word was handled since boot
#define AUDIO_SERVICER_WAKE_TIMING_FLAG_LOCATED   (1 << 1)  // and it was located

// AUDIO_SERVICER_CMD_SPEAKER_EQ_STATUS
#define AUDIO_SERVICER_SPEAKER_EQ_STATUS_VERSION  1
#define AUDIO_SERVICER_SPEAKER_EQ_STATUS_BYTES    10
