#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * Tells an interfering talker (a TV) from the talker the beam points at, for
 * the IC hold decision in MIC_MODE_BEAM.
 *
 * lib_voice stops adapting the IC while the VNR hears speech, so it does not
 * learn to cancel the talker. A TV is speech too, so against a TV the IC never
 * adapts. The beams tell the two apart: the blocking beam cancels what comes
 * from the steered direction and passes the rest, so the talker is much
 * louder in the target beam, and a TV about as loud in both.
 *
 * Per frame, on both beams before the IC:
 *   - energy of the first difference: the blocking beam is attenuated below
 *     ~1 kHz, so the comparison has to weigh the band above it
 *   - minus the steady noise (fan), averaged over the frames without speech.
 *     It lifts the blocking beam whoever talks, and would hide the talker
 *   - interferer: the blocking beam is clearly above its noise and the target
 *     beam less than DIR_HOLD_RATIO_DB above the blocking beam
 * The IC may adapt on an interferer frame once most of the speech of the last
 * seconds was an interferer. A wake word from outside the beam looks like one
 * as well, but is over before that; adapting on it would cancel it.
 */
#ifndef DIR_HOLD_RATIO_DB
#define DIR_HOLD_RATIO_DB           4.0f
#endif
/* Weight of the previous ratio (dB), ~30 ms */
#define DIR_HOLD_RATIO_ALPHA        0.6f
/* The blocking beam must be this many times its steady noise */
#ifndef DIR_HOLD_MIN_EXCESS
#define DIR_HOLD_MIN_EXCESS         2.0f
#endif
/* Averaging of the steady noise, frames (~0.5 s) */
#define DIR_HOLD_NOISE_FRAMES       33
/* Averaging of the interferer share, frames of speech (~3 s), and the share needed */
#ifndef DIR_HOLD_SHARE_FRAMES
#define DIR_HOLD_SHARE_FRAMES       200
#endif
#ifndef DIR_HOLD_MIN_SHARE
#define DIR_HOLD_MIN_SHARE          0.5f
#endif

/* VNR for ic_adapt() on such a frame: below the hold threshold of 0.5 */
#define DIR_HOLD_ADAPT_VNR          0.4f

typedef struct {
    float noise_target;     /* steady noise energy in the target beam ... */
    float noise_block;      /* ... and in the blocking beam */
    uint32_t noise_frames;
    float ratio_db;         /* smoothed target over blocking beam */
    float share;            /* share of the recent speech frames that were an interferer */
} dir_hold_t;

void dir_hold_init(dir_hold_t *hold);

/** Mean square of the first difference of a beam, full scale = 1.0. */
float dir_hold_energy(const int32_t *beam, size_t count);

/**
 * \param target_energy, block_energy  dir_hold_energy() of the beams, before the IC
 * \param speech    non-zero while the VNR hears speech, whoever talks
 * \return          non-zero if the speech is an interferer the IC may adapt on
 */
int dir_hold_update(dir_hold_t *hold, float target_energy, float block_energy, int speech);
