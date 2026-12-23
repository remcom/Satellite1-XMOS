#include "audio/speaker_eq.h"

#include <math.h>
#include <string.h>

#include "xmath/xmath.h"

#define CHANNELS            2
/* Changes crossfade from the old filters to the new ones */
#define FADE_BLOCKS         5

/* The filters run with 24 dB of headroom, their output is stored with 36 dB */
#define FILTER_HEADROOM     4
#define OUT_HEADROOM        6
#define ONE_Q30             (1 << 30)
/* Highest gain at the output of any filter: 6 dB under the headroom, for transients */
#define MAX_FILTER_GAIN     8.0f

/* The limiter recovers with a time constant of 100 ms, in blocks of 1 ms */
#define RELEASE_BLOCKS      100
#define GAIN_RECOVERED      (ONE_Q30 - (ONE_Q30 >> 11))

/*
 * Processing longer than this per 15 ms frame, several frames in a row, could
 * starve the DAC. The time includes preemption, so single peaks don't count.
 */
#define OVERLOAD_US         8000
#define OVERLOAD_FRAMES     3

#define PI_F                3.14159265f

#define MEMORY_BARRIER()    __asm__ volatile("" ::: "memory")

typedef struct {
    uint32_t active;            /* 0: passes the audio unchanged */
    int32_t pre_q30;
    int32_t post_q30;           /* boost, in the scale of the output headroom */
    int32_t post_shr;
    int32_t ceiling;            /* limiter threshold, in the scale of the output headroom */
    unsigned filter_count;
    int32_t coef[5][8];         /* layout of filter_biquad_s32_t */
} design_t;

typedef struct {
    design_t design;
    filter_biquad_s32_t filter[CHANNELS];
} chain_t;

/* Written by the control task: odd while it changes shared_design */
static volatile uint32_t shared_seq;
static design_t shared_design;
static uint8_t shared_config[SPEAKER_EQ_CONFIG_BYTES];

/* Owned by the speaker task */
static uint32_t loaded_seq;
static chain_t chains[2];
static unsigned current;                                /* index of the playing chain */
static unsigned fade_left;                              /* blocks */
static unsigned running;                                /* 0: off, only the delay */
static int32_t raw_tail[CHANNELS][SPEAKER_EQ_BLOCK];    /* last block of input */
static int32_t delayed[CHANNELS][SPEAKER_EQ_BLOCK];     /* block the limiter holds back */
static int32_t delayed_need;                            /* gain that block needs */
static int32_t limiter_gain;
static unsigned overload_run;
static unsigned overloaded;

/* Single words for the status */
static volatile uint32_t status_state;
static volatile int32_t status_min_gain;
static volatile uint32_t status_time_us;
static volatile uint32_t status_max_time_us;

/* ------------------------------------------------------------ filter design */

/* b0, b1, b2, a1, a2 with a0 = 1 */
typedef struct {
    double c[5];
} section_t;

/*
 * Audio EQ Cookbook (R. Bristow-Johnson) filters. 1 - cos(w) is computed from
 * sin(w/2): with low frequencies all of the filter is in the bits that cosf()
 * would round off.
 */
static section_t design_section(speaker_eq_filter_type_t type, float freq, float gain_db, float q)
{
    const float half_w = PI_F * freq / SPEAKER_EQ_SAMPLE_RATE;
    const float sin_half = sinf(half_w);
    const double omc = 2.0 * (double) sin_half * (double) sin_half;     /* 1 - cos(w) */
    const double cosw = 1.0 - omc;
    const double alpha = (double) (sin_half * cosf(half_w) / q);        /* sin(w) / 2Q */
    const double A = (double) powf(10.0f, gain_db / 40.0f);
    double b0, b1, b2, a0, a1, a2;

    switch (type) {
    case SPEAKER_EQ_FILTER_PEAK:
        b0 = 1.0 + alpha * A;
        b1 = -2.0 * cosw;
        b2 = 1.0 - alpha * A;
        a0 = 1.0 + alpha / A;
        a1 = b1;
        a2 = 1.0 - alpha / A;
        break;
    case SPEAKER_EQ_FILTER_LOW_SHELF:
    case SPEAKER_EQ_FILTER_HIGH_SHELF: {
        /* The high shelf is the low shelf with cos(w) negated, and b1 and a1 with it */
        const double s = (type == SPEAKER_EQ_FILTER_LOW_SHELF) ? 1.0 : -1.0;
        const double c = s * cosw;
        const double k = 2.0 * (double) sqrtf((float) A) * alpha;
        b0 = A * ((A + 1.0) - (A - 1.0) * c + k);
        b1 = s * 2.0 * A * ((A - 1.0) - (A + 1.0) * c);
        b2 = A * ((A + 1.0) - (A - 1.0) * c - k);
        a0 = (A + 1.0) + (A - 1.0) * c + k;
        a1 = s * -2.0 * ((A - 1.0) + (A + 1.0) * c);
        a2 = (A + 1.0) + (A - 1.0) * c - k;
        break;
    }
    case SPEAKER_EQ_FILTER_HIGH_PASS:
        b0 = (1.0 + cosw) / 2.0;
        b1 = -2.0 * b0;
        b2 = b0;
        a0 = 1.0 + alpha;
        a1 = -2.0 * cosw;
        a2 = 1.0 - alpha;
        break;
    default: /* SPEAKER_EQ_FILTER_LOW_PASS */
        b0 = omc / 2.0;
        b1 = omc;
        b2 = b0;
        a0 = 1.0 + alpha;
        a1 = -2.0 * cosw;
        a2 = 1.0 - alpha;
        break;
    }

    const double inv = 1.0 / a0;
    const section_t section = { { b0 * inv, b1 * inv, b2 * inv, a1 * inv, a2 * inv } };
    return section;
}

/* |c0 + c1/z + c2/z^2|^2 as polynomial in sin^2(w/2), without cancellation at low frequencies */
typedef struct {
    float k0, k1, k2;
} poly_mag_t;

static poly_mag_t poly_mag(double c0, double c1, double c2)
{
    const float sum = (float) (c0 + c1 + c2);
    const float diff = (float) (c0 - c2);
    const float outer = (float) (c0 + c2);
    const poly_mag_t p = {
        sum * sum,
        -4.0f * (sum * outer - diff * diff),
        16.0f * (float) (c0 * c2),
    };
    return p;
}

static float poly_eval(const poly_mag_t *p, float phi)
{
    return p->k0 + phi * (p->k1 + phi * p->k2);
}

/* Highest gain at the output of any section, on a grid and at the filter frequencies */
static float max_gain(const section_t *sections, const float *freqs, unsigned count, float pre)
{
    poly_mag_t num[SPEAKER_EQ_MAX_FILTERS];
    poly_mag_t den[SPEAKER_EQ_MAX_FILTERS];
    for (unsigned i = 0; i < count; i++) {
        const double *c = sections[i].c;
        num[i] = poly_mag(c[0], c[1], c[2]);
        den[i] = poly_mag(1.0, c[3], c[4]);
    }

    float highest = 0.0f;
    float grid = 15.0f;
    for (unsigned n = 0; n < 48 + count; n++) {
        const float freq = (n < 48) ? grid : freqs[n - 48];
        grid *= 1.168f;     /* up to 22 kHz */
        const float s = sinf(PI_F * freq / SPEAKER_EQ_SAMPLE_RATE);
        const float phi = s * s;
        float mag2 = pre * pre;
        for (unsigned i = 0; i < count; i++) {
            mag2 *= poly_eval(&num[i], phi) / poly_eval(&den[i], phi);
            if (mag2 > highest) {
                highest = mag2;
            }
        }
    }
    return sqrtf(highest);
}

static int32_t to_q30(double x)
{
    const double scaled = x * (double) ONE_Q30;
    if (scaled >= (double) INT32_MAX) {
        return INT32_MAX;
    }
    return (int32_t) (scaled + (scaled < 0.0 ? -0.5 : 0.5));
}

static unsigned get_u16(const uint8_t *p)
{
    return p[0] | ((unsigned) p[1] << 8);
}

static speaker_eq_result_t make_design(const uint8_t *config, design_t *design)
{
    /* Only the control task designs: static, as all servicer stacks are sized for the deepest command */
    static section_t sections[SPEAKER_EQ_MAX_FILTERS];
    static float freqs[SPEAKER_EQ_MAX_FILTERS];
    unsigned count = 0;

    const int preamp = (int8_t) config[1];
    const unsigned ceiling = config[2];
    if (config[0] != SPEAKER_EQ_CONFIG_VERSION || preamp < -48 || preamp > 24 || ceiling > 24 || config[3] != 0) {
        return SPEAKER_EQ_ERR_INVALID;
    }

    memset(design, 0, sizeof(*design));
    double boost = 1.0;
    for (unsigned i = 0; i < SPEAKER_EQ_MAX_FILTERS; i++) {
        const uint8_t *p = &config[SPEAKER_EQ_HEADER_BYTES + i * SPEAKER_EQ_FILTER_BYTES];
        const unsigned type = p[0];
        const unsigned freq = get_u16(&p[1]);
        const int gain = (int16_t) get_u16(&p[3]);
        const unsigned q = get_u16(&p[5]);
        if (type == SPEAKER_EQ_FILTER_NONE) {
            continue;
        }
        const int uses_gain = type <= SPEAKER_EQ_FILTER_HIGH_SHELF;
        if (type >= SPEAKER_EQ_FILTER_COUNT || freq < 20 || freq > 20000 || q < 10 || q > 1000 ||
            gain < -3000 || gain > 1200 || (!uses_gain && gain != 0)) {
            return SPEAKER_EQ_ERR_INVALID;
        }
        if (uses_gain && gain == 0) {
            continue;
        }

        section_t *s = &sections[count];
        *s = design_section((speaker_eq_filter_type_t) type, (float) freq, (float) gain / 100.0f, (float) q / 100.0f);
        /* Coefficients must be within +-2: what a boosting filter exceeds goes to the gain at the end */
        double largest = 0.0;
        for (unsigned k = 0; k < 3; k++) {
            const double mag = s->c[k] < 0.0 ? -s->c[k] : s->c[k];
            largest = mag > largest ? mag : largest;
        }
        if (largest > 1.99) {
            const double scale = largest / 1.99;
            for (unsigned k = 0; k < 3; k++) {
                s->c[k] /= scale;
            }
            boost *= scale;
        }
        for (unsigned k = 0; k < 5; k++) {
            design->coef[k][count] = to_q30(k < 3 ? s->c[k] : -s->c[k]);
        }
        freqs[count] = (float) freq;
        count++;
    }

    design->ceiling = (int32_t) (powf(10.0f, -(float) ceiling / 40.0f) * (float) (1 << (31 - OUT_HEADROOM)));
    if (count == 0 && preamp == 0) {
        /* Nothing to do: no limiting either */
        design->ceiling = 1 << (31 - OUT_HEADROOM);
        return SPEAKER_EQ_OK;
    }

    /* Attenuation goes before the filters and boost after them, to keep the headroom */
    const float preamp_gain = powf(10.0f, (float) preamp / 40.0f);
    const float pre = preamp < 0 ? preamp_gain : 1.0f;
    if (preamp > 0) {
        boost *= (double) preamp_gain;
    }
    if (count > 0 && max_gain(sections, freqs, count, pre) > MAX_FILTER_GAIN) {
        return SPEAKER_EQ_ERR_GAIN;
    }

    boost /= (double) (1 << (OUT_HEADROOM - FILTER_HEADROOM));
    while (boost >= 1.99) {
        boost /= 2.0;
        design->post_shr--;
    }
    design->active = 1;
    design->pre_q30 = to_q30((double) pre);
    design->post_q30 = to_q30(boost);
    design->filter_count = count;
    return SPEAKER_EQ_OK;
}

/* ------------------------------------------------------------- control task */

void speaker_eq_init(void)
{
    static const uint8_t off[SPEAKER_EQ_CONFIG_BYTES] = { SPEAKER_EQ_CONFIG_VERSION };

    shared_seq = 0;
    memcpy(shared_config, off, sizeof(shared_config));
    loaded_seq = 0;
    memset(chains, 0, sizeof(chains));
    chains[0].design.ceiling = 1 << (31 - OUT_HEADROOM);
    current = 0;
    fade_left = 0;
    running = 0;
    memset(raw_tail, 0, sizeof(raw_tail));
    overload_run = 0;
    overloaded = 0;
    status_state = SPEAKER_EQ_STATE_OFF;
    status_min_gain = ONE_Q30;
    status_time_us = 0;
    status_max_time_us = 0;
}

speaker_eq_result_t speaker_eq_set_config(const uint8_t config[SPEAKER_EQ_CONFIG_BYTES])
{
    static design_t design;
    const speaker_eq_result_t result = make_design(config, &design);
    if (result != SPEAKER_EQ_OK) {
        return result;
    }

    shared_seq++;
    MEMORY_BARRIER();
    shared_design = design;
    MEMORY_BARRIER();
    shared_seq++;
    memcpy(shared_config, config, sizeof(shared_config));
    return SPEAKER_EQ_OK;
}

void speaker_eq_get_config(uint8_t config[SPEAKER_EQ_CONFIG_BYTES])
{
    memcpy(config, shared_config, sizeof(shared_config));
}

void speaker_eq_read_status(speaker_eq_status_t *status)
{
    const float gain = (float) status_min_gain / (float) ONE_Q30;
    status_min_gain = ONE_Q30;
    const uint32_t time_us = status_time_us;
    const uint32_t max_time_us = status_max_time_us;
    status_max_time_us = 0;

    status->state = (speaker_eq_state_t) status_state;
    status->limiter_cdb = (gain < 1.0f) ? (uint16_t) (-2000.0f * log10f(gain) + 0.5f) : 0;
    status->time_us = time_us > UINT16_MAX ? UINT16_MAX : (uint16_t) time_us;
    status->max_time_us = max_time_us > UINT16_MAX ? UINT16_MAX : (uint16_t) max_time_us;
}

/* ------------------------------------------------------------- speaker task */

/* Makes the given design (NULL: off) the playing chain, fading over from the present one. */
static void start_chain(const design_t *design)
{
    if (!running) {
        for (unsigned ch = 0; ch < CHANNELS; ch++) {
            vect_s32_shr(delayed[ch], raw_tail[ch], SPEAKER_EQ_BLOCK, OUT_HEADROOM);
        }
        delayed_need = ONE_Q30;
        limiter_gain = ONE_Q30;
        running = 1;
    }

    current ^= 1;
    chain_t *chain = &chains[current];
    memset(chain, 0, sizeof(*chain));
    if (design != NULL) {
        chain->design = *design;
    } else {
        chain->design.ceiling = 1 << (31 - OUT_HEADROOM);
    }
    for (unsigned ch = 0; ch < CHANNELS; ch++) {
        chain->filter[ch].biquad_count = chain->design.filter_count;
        memcpy(chain->filter[ch].coef, chain->design.coef, sizeof(chain->filter[ch].coef));
    }
    fade_left = FADE_BLOCKS;
}

static void load_config(void)
{
    static design_t design;

    const uint32_t seq = shared_seq;
    if (seq == loaded_seq || (seq & 1)) {
        return;
    }
    MEMORY_BARRIER();
    design = shared_design;
    MEMORY_BARRIER();
    if (shared_seq != seq) {
        return;     /* changed meanwhile, the next frame gets it */
    }
    loaded_seq = seq;
    overloaded = 0;
    overload_run = 0;
    if (design.active || chains[current].design.active) {
        start_chain(&design);
    }
}

static void run_chain(chain_t *chain, unsigned ch, int32_t *out, const int32_t *in)
{
    const design_t *d = &chain->design;
    if (!d->active) {
        vect_s32_shr(out, in, SPEAKER_EQ_BLOCK, OUT_HEADROOM);
        return;
    }
    vect_s32_scale(out, in, SPEAKER_EQ_BLOCK, d->pre_q30, FILTER_HEADROOM, 0);
    if (d->filter_count > 0) {
        for (unsigned i = 0; i < SPEAKER_EQ_BLOCK; i++) {
            out[i] = filter_biquad_sat_s32(&chain->filter[ch], out[i]);
        }
    }
    vect_s32_scale(out, out, SPEAKER_EQ_BLOCK, d->post_q30, d->post_shr, 0);
}

/*
 * Plays the delayed block and stores the new one. The gain ramps down over
 * the block before a peak, so the peak itself is already at the ceiling. Both
 * channels get the same gain, to keep the stereo image.
 */
static void limit(int32_t block[CHANNELS][SPEAKER_EQ_BLOCK], int32_t *out[CHANNELS], int32_t ceiling)
{
    int32_t peak = 0;
    for (unsigned ch = 0; ch < CHANNELS; ch++) {
        const int32_t high = vect_s32_max(block[ch], SPEAKER_EQ_BLOCK);
        const int32_t low = vect_s32_min(block[ch], SPEAKER_EQ_BLOCK);
        const int32_t mag = (low < -INT32_MAX) ? INT32_MAX : -low;
        peak = high > peak ? high : peak;
        peak = mag > peak ? mag : peak;
    }
    int32_t need = ONE_Q30;
    if (peak > ceiling) {
        need = (int32_t) ((float) ceiling / (float) peak * (float) ONE_Q30);
    }

    int32_t target = limiter_gain + (ONE_Q30 - limiter_gain) / RELEASE_BLOCKS;
    if (target > GAIN_RECOVERED) {
        target = ONE_Q30;
    }
    target = need < target ? need : target;
    target = delayed_need < target ? delayed_need : target;

    if (limiter_gain == ONE_Q30 && target == ONE_Q30) {
        for (unsigned ch = 0; ch < CHANNELS; ch++) {
            vect_s32_shl(out[ch], delayed[ch], SPEAKER_EQ_BLOCK, OUT_HEADROOM);
        }
    } else {
        const int32_t step = (target - limiter_gain) / SPEAKER_EQ_BLOCK;
        for (unsigned ch = 0; ch < CHANNELS; ch++) {
            int32_t gain = limiter_gain;
            for (unsigned i = 0; i < SPEAKER_EQ_BLOCK; i++) {
                gain += step;
                const int64_t x = ((int64_t) delayed[ch][i] * gain) >> (30 - OUT_HEADROOM);
                out[ch][i] = x > INT32_MAX ? INT32_MAX : (x < -INT32_MAX ? -INT32_MAX : (int32_t) x);
            }
        }
        if (target < status_min_gain) {
            status_min_gain = target;
        }
    }

    limiter_gain = target;
    delayed_need = need;
    memcpy(delayed, block, sizeof(delayed));
}

void speaker_eq_process(int32_t *samples, size_t frame_count)
{
    int32_t tail[CHANNELS][SPEAKER_EQ_BLOCK];
    for (unsigned ch = 0; ch < CHANNELS; ch++) {
        memcpy(tail[ch], &samples[ch * frame_count + frame_count - SPEAKER_EQ_BLOCK], sizeof(tail[ch]));
    }

    load_config();

    if (!running) {
        for (unsigned ch = 0; ch < CHANNELS; ch++) {
            int32_t *x = &samples[ch * frame_count];
            memmove(&x[SPEAKER_EQ_BLOCK], x, (frame_count - SPEAKER_EQ_BLOCK) * sizeof(int32_t));
            memcpy(x, raw_tail[ch], sizeof(raw_tail[ch]));
        }
    } else {
        for (size_t pos = 0; pos < frame_count; pos += SPEAKER_EQ_BLOCK) {
            int32_t block[CHANNELS][SPEAKER_EQ_BLOCK];
            int32_t *out[CHANNELS];
            for (unsigned ch = 0; ch < CHANNELS; ch++) {
                out[ch] = &samples[ch * frame_count + pos];
                run_chain(&chains[current], ch, block[ch], out[ch]);
                if (fade_left > 0) {
                    int32_t old[SPEAKER_EQ_BLOCK];
                    const int32_t fade_len = FADE_BLOCKS * SPEAKER_EQ_BLOCK;
                    int32_t weight = (int32_t) (FADE_BLOCKS - fade_left) * SPEAKER_EQ_BLOCK;
                    run_chain(&chains[current ^ 1], ch, old, out[ch]);
                    for (unsigned i = 0; i < SPEAKER_EQ_BLOCK; i++, weight++) {
                        block[ch][i] = (int32_t) (((int64_t) block[ch][i] * weight +
                                                   (int64_t) old[i] * (fade_len - weight)) / fade_len);
                    }
                }
            }
            if (fade_left > 0) {
                fade_left--;
            }
            limit(block, out, chains[current].design.ceiling);
        }
        if (!chains[current].design.active && fade_left == 0 &&
            limiter_gain == ONE_Q30 && delayed_need == ONE_Q30) {
            running = 0;
        }
    }

    memcpy(raw_tail, tail, sizeof(raw_tail));
    status_state = overloaded ? SPEAKER_EQ_STATE_OVERLOAD
                 : chains[current].design.active ? SPEAKER_EQ_STATE_ACTIVE : SPEAKER_EQ_STATE_OFF;
}

void speaker_eq_account_time(uint32_t us)
{
    status_time_us = us;
    if (us > status_max_time_us) {
        status_max_time_us = us;
    }
    if (!chains[current].design.active || us <= OVERLOAD_US) {
        overload_run = 0;
    } else if (++overload_run == OVERLOAD_FRAMES) {
        overloaded = 1;
        start_chain(NULL);
    }
}
