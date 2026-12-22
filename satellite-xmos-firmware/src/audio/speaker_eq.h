#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * Parametric equalizer and limiter on the speaker path (48 kHz stereo), before
 * the DAC and the AEC reference, so the echo canceller sees what is played.
 *
 *   in -> headroom + attenuation -> biquads -> boost -> look-ahead limiter -> out
 *
 * One task calls speaker_eq_process(), one other task the rest.
 */

#define SPEAKER_EQ_SAMPLE_RATE      48000
#define SPEAKER_EQ_MAX_FILTERS      8
/* Look-ahead of the limiter: a fixed delay, also while the EQ is off */
#define SPEAKER_EQ_BLOCK            48

/* Configuration as sent by the host, little endian:
 *   0  u8   SPEAKER_EQ_CONFIG_VERSION
 *   1  i8   preamp, 0.5 dB steps (-24..+12 dB)
 *   2  u8   limiter ceiling below full scale, 0.5 dB steps (0..12 dB)
 *   3  u8   reserved, 0
 *   4  8 filters of 7 bytes, applied in order:
 *        0  u8   speaker_eq_filter_type_t
 *        1  u16  frequency in Hz (20..20000)
 *        3  i16  gain in 0.01 dB (-30..+12 dB; peak and shelves, else 0)
 *        5  u16  Q in 0.01 (0.1..10)
 * All filters without effect and a 0 dB preamp switch the EQ off (bit exact).
 */
#define SPEAKER_EQ_CONFIG_VERSION   1
#define SPEAKER_EQ_HEADER_BYTES     4
#define SPEAKER_EQ_FILTER_BYTES     7
#define SPEAKER_EQ_CONFIG_BYTES     (SPEAKER_EQ_HEADER_BYTES + SPEAKER_EQ_MAX_FILTERS * SPEAKER_EQ_FILTER_BYTES)

typedef enum {
    SPEAKER_EQ_FILTER_NONE = 0,
    SPEAKER_EQ_FILTER_PEAK,
    SPEAKER_EQ_FILTER_LOW_SHELF,
    SPEAKER_EQ_FILTER_HIGH_SHELF,
    SPEAKER_EQ_FILTER_HIGH_PASS,    /* 12 dB/oct; use two for 24 dB/oct */
    SPEAKER_EQ_FILTER_LOW_PASS,     /* 12 dB/oct */
    SPEAKER_EQ_FILTER_COUNT
} speaker_eq_filter_type_t;

typedef enum {
    SPEAKER_EQ_STATE_OFF = 0,
    SPEAKER_EQ_STATE_ACTIVE,
    SPEAKER_EQ_STATE_OVERLOAD,      /* switched off: it took too long; a new configuration retries */
} speaker_eq_state_t;

typedef enum {
    SPEAKER_EQ_OK = 0,
    SPEAKER_EQ_ERR_INVALID,         /* unknown version or a value out of range */
    SPEAKER_EQ_ERR_GAIN,            /* the filters boost more than the headroom allows */
} speaker_eq_result_t;

typedef struct {
    speaker_eq_state_t state;
    uint16_t limiter_cdb;           /* deepest limiting since the previous read, 0.01 dB */
    uint16_t time_us;               /* last frame */
    uint16_t max_time_us;           /* since the previous read */
} speaker_eq_status_t;

void speaker_eq_init(void);

/** Applies a configuration, or keeps the current one when it is rejected. */
speaker_eq_result_t speaker_eq_set_config(const uint8_t config[SPEAKER_EQ_CONFIG_BYTES]);
/** The last accepted configuration. */
void speaker_eq_get_config(uint8_t config[SPEAKER_EQ_CONFIG_BYTES]);
void speaker_eq_read_status(speaker_eq_status_t *status);

/**
 * Processes a frame in place.
 *
 * \param samples     2 x frame_count samples, channel major
 * \param frame_count a multiple of SPEAKER_EQ_BLOCK
 */
void speaker_eq_process(int32_t *samples, size_t frame_count);

/** Called after every speaker_eq_process() with the time it took. */
void speaker_eq_account_time(uint32_t us);
