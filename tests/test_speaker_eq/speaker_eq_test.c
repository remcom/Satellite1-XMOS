/* Host test of src/audio/speaker_eq.c: measures the filters with sines, and checks the limiter and switching. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio/speaker_eq.h"

#define FRAME   720
#define FS      48000.0
#define PI      3.14159265358979323846

static int failures;

#define CHECK(cond, ...) do { \
        if (!(cond)) { \
            failures++; \
            printf("FAIL %s:%d: ", __func__, __LINE__); \
            printf(__VA_ARGS__); \
            printf("\n"); \
        } \
    } while (0)

typedef struct {
    int type;
    double freq, gain, q;
} filter_t;

static void make_config(uint8_t *c, double preamp, double ceiling, const filter_t *f, unsigned n)
{
    memset(c, 0, SPEAKER_EQ_CONFIG_BYTES);
    c[0] = SPEAKER_EQ_CONFIG_VERSION;
    c[1] = (uint8_t) (int8_t) lround(preamp * 2);
    c[2] = (uint8_t) lround(-ceiling * 2);
    for (unsigned i = 0; i < n; i++) {
        uint8_t *p = &c[SPEAKER_EQ_HEADER_BYTES + i * SPEAKER_EQ_FILTER_BYTES];
        const unsigned freq = (unsigned) f[i].freq;
        const uint16_t gain = (uint16_t) (int16_t) lround(f[i].gain * 100);
        const unsigned q = (unsigned) lround(f[i].q * 100);
        p[0] = (uint8_t) f[i].type;
        p[1] = freq & 0xFF;
        p[2] = freq >> 8;
        p[3] = gain & 0xFF;
        p[4] = gain >> 8;
        p[5] = q & 0xFF;
        p[6] = q >> 8;
    }
}

static speaker_eq_result_t set(double preamp, double ceiling, const filter_t *f, unsigned n)
{
    uint8_t c[SPEAKER_EQ_CONFIG_BYTES];
    make_config(c, preamp, ceiling, f, n);
    return speaker_eq_set_config(c);
}

static int32_t frame[2][FRAME];

/* Gain in dB of a sine through the running EQ, measured over a second after settling a second */
static double measure(double freq, double amplitude)
{
    double re = 0, im = 0;
    long t = 0;
    for (int n = 0; n < 135; n++) {
        for (int i = 0; i < FRAME; i++) {
            const int32_t x = (int32_t) lround(amplitude * 2147483647.0 * sin(2 * PI * freq * (double) (t + i) / FS));
            frame[0][i] = x;
            frame[1][i] = x;
        }
        speaker_eq_process(&frame[0][0], FRAME);
        for (int i = 0; i < FRAME; i++, t++) {
            if (t >= 48000 && t < 96000) {    /* whole cycles */
                re += frame[1][i] / 2147483648.0 * cos(2 * PI * freq * (double) t / FS);
                im += frame[1][i] / 2147483648.0 * sin(2 * PI * freq * (double) t / FS);
            }
        }
    }
    return 20 * log10(2 * sqrt(re * re + im * im) / FS / amplitude);
}

static void check_gain(double freq, double expected, double tolerance)
{
    const double got = measure(freq, 0.05);
    CHECK(fabs(got - expected) <= tolerance, "%.0f Hz: %.3f dB, expected %.3f", freq, got, expected);
}

static void test_off_is_a_bit_exact_delay(void)
{
    speaker_eq_init();
    static int32_t history[2][SPEAKER_EQ_BLOCK];
    static int32_t in[2][FRAME];
    for (int n = 0; n < 5; n++) {
        for (int ch = 0; ch < 2; ch++) {
            for (int i = 0; i < FRAME; i++) {
                in[ch][i] = (int32_t) ((uint32_t) rand() * 2654435761u);
            }
        }
        memcpy(frame, in, sizeof(frame));
        speaker_eq_process(&frame[0][0], FRAME);
        for (int ch = 0; ch < 2; ch++) {
            CHECK(memcmp(frame[ch], history[ch], sizeof(history[ch])) == 0, "start of frame %d", n);
            CHECK(memcmp(&frame[ch][SPEAKER_EQ_BLOCK], in[ch], (FRAME - SPEAKER_EQ_BLOCK) * 4) == 0, "frame %d", n);
            memcpy(history[ch], &in[ch][FRAME - SPEAKER_EQ_BLOCK], sizeof(history[ch]));
        }
    }
}

static void test_filters(void)
{
    speaker_eq_init();
    const filter_t peak = { SPEAKER_EQ_FILTER_PEAK, 1000, -9, 2 };
    CHECK(set(0, 0, &peak, 1) == SPEAKER_EQ_OK, "peak");
    check_gain(1000, -9, 0.01);
    check_gain(30, 0, 0.02);
    check_gain(20000, 0, 0.05);

    const filter_t boost = { SPEAKER_EQ_FILTER_PEAK, 12000, 12, 0.5 };
    CHECK(set(0, 0, &boost, 1) == SPEAKER_EQ_OK, "peak boost");
    check_gain(12000, 12, 0.01);

    const filter_t low = { SPEAKER_EQ_FILTER_LOW_SHELF, 300, 6, 0.71 };
    CHECK(set(0, 0, &low, 1) == SPEAKER_EQ_OK, "low shelf");
    check_gain(20, 6, 0.05);
    check_gain(300, 3, 0.05);
    check_gain(10000, 0, 0.02);

    const filter_t high = { SPEAKER_EQ_FILTER_HIGH_SHELF, 3000, 12, 0.71 };
    CHECK(set(0, 0, &high, 1) == SPEAKER_EQ_OK, "high shelf");
    check_gain(100, 0, 0.02);
    check_gain(3000, 6, 0.05);
    check_gain(20000, 12, 0.05);

    const filter_t hp = { SPEAKER_EQ_FILTER_HIGH_PASS, 100, 0, 0.71 };
    CHECK(set(0, 0, &hp, 1) == SPEAKER_EQ_OK, "high pass");
    check_gain(100, 20 * log10(0.71), 0.05);
    check_gain(25, -24.1, 0.2);
    check_gain(5000, 0, 0.02);

    const filter_t lp = { SPEAKER_EQ_FILTER_LOW_PASS, 1000, 0, 0.71 };
    CHECK(set(0, 0, &lp, 1) == SPEAKER_EQ_OK, "low pass");
    check_gain(1000, 20 * log10(0.71), 0.05);
    check_gain(50, 0, 0.02);

    /* The lowest and narrowest filter: worst case for the coefficient precision */
    const filter_t narrow = { SPEAKER_EQ_FILTER_PEAK, 20, 12, 10 };
    CHECK(set(-6, 0, &narrow, 1) == SPEAKER_EQ_OK, "narrow");
    check_gain(20, 6, 0.3);
    check_gain(1000, -6, 0.02);

    /* All filters in a row, with a preamp */
    filter_t all[SPEAKER_EQ_MAX_FILTERS];
    for (int i = 0; i < SPEAKER_EQ_MAX_FILTERS; i++) {
        all[i] = (filter_t) { SPEAKER_EQ_FILTER_PEAK, 2000, i % 2 ? 3 : -4, 1 };
    }
    CHECK(set(6, 0, all, SPEAKER_EQ_MAX_FILTERS) == SPEAKER_EQ_OK, "all");
    check_gain(2000, 2, 0.02);
    check_gain(30, 6, 0.02);
}

static int32_t peak_of_frame(void)
{
    int32_t peak = 0;
    for (int ch = 0; ch < 2; ch++) {
        for (int i = 0; i < FRAME; i++) {
            const int32_t mag = frame[ch][i] == INT32_MIN ? INT32_MAX : abs(frame[ch][i]);
            peak = mag > peak ? mag : peak;
        }
    }
    return peak;
}

static void test_limiter(void)
{
    speaker_eq_init();
    const filter_t f[] = {
        { SPEAKER_EQ_FILTER_LOW_SHELF, 200, 9, 0.71 },
        { SPEAKER_EQ_FILTER_PEAK, 5000, 9, 3 },
    };
    CHECK(set(8, -1, f, 2) == SPEAKER_EQ_OK, "config");
    const double ceiling = pow(10, -1 / 20.0) * 2147483648.0;
    int32_t highest = 0;
    for (int n = 0; n < 200; n++) {
        for (int i = 0; i < FRAME; i++) {
            /* Bursts of full scale noise, square waves and silence */
            const int kind = (n * FRAME + i) / 5000 % 3;
            const int32_t x = kind == 0 ? (int32_t) ((uint32_t) rand() * 2654435761u)
                            : kind == 1 ? ((n * FRAME + i) / 200 % 2 ? INT32_MAX : INT32_MIN) : 0;
            frame[0][i] = x;
            frame[1][i] = x / 2;
        }
        speaker_eq_process(&frame[0][0], FRAME);
        const int32_t peak = peak_of_frame();
        highest = (n > 0 && peak > highest) ? peak : highest;
    }
    CHECK(highest <= ceiling * 1.0005, "%.4f over the ceiling", highest / ceiling);
    CHECK(highest > ceiling * 0.9, "only %.4f of the ceiling", highest / ceiling);

    speaker_eq_status_t status;
    speaker_eq_read_status(&status);
    CHECK(status.state == SPEAKER_EQ_STATE_ACTIVE, "state %d", status.state);
    CHECK(status.limiter_cdb > 800 && status.limiter_cdb < 3000, "limited %u cdB", status.limiter_cdb);

    /* Recovers, and leaves quiet audio alone */
    const double got = measure(1000, 0.01);
    CHECK(fabs(got - 8.05) < 0.3, "after limiting: %.3f dB", got);
    speaker_eq_read_status(&status);
    speaker_eq_process(&frame[0][0], FRAME);
    speaker_eq_read_status(&status);
    CHECK(status.limiter_cdb == 0, "still limiting %u cdB", status.limiter_cdb);
}

static void test_channels_are_separate(void)
{
    speaker_eq_init();
    const filter_t f = { SPEAKER_EQ_FILTER_PEAK, 1000, 6, 1 };
    set(0, 0, &f, 1);
    for (int n = 0; n < 10; n++) {
        for (int i = 0; i < FRAME; i++) {
            frame[0][i] = (int32_t) (1e8 * sin(2 * PI * 1000 * (n * FRAME + i) / FS));
            frame[1][i] = 0;
        }
        speaker_eq_process(&frame[0][0], FRAME);
        for (int i = 0; i < FRAME; i++) {
            CHECK(frame[1][i] == 0, "crosstalk");
        }
    }
}

/* The largest second difference of a sine shows any step in it */
static void test_switching_does_not_click(void)
{
    speaker_eq_init();
    const filter_t a = { SPEAKER_EQ_FILTER_LOW_SHELF, 200, 6, 0.71 };
    const filter_t b[] = { { SPEAKER_EQ_FILTER_LOW_SHELF, 200, -6, 0.71 }, { SPEAKER_EQ_FILTER_PEAK, 3000, -8, 2.7 } };
    const double w = 2 * PI * 300 / FS;
    const double amplitude = 5e8;
    double last[2] = { 0, 0 };
    double worst = 0;
    for (int n = 0; n < 60; n++) {
        switch (n) {
        case 10: set(0, -1, &a, 1); break;
        case 20: set(-3, -1, b, 2); break;
        case 30: set(0, 0, NULL, 0); break;
        case 40: set(0, -1, b, 2); break;
        case 50: set(0, 0, NULL, 0); break;
        }
        for (int i = 0; i < FRAME; i++) {
            frame[0][i] = frame[1][i] = (int32_t) (amplitude * sin(w * (n * FRAME + i)));
        }
        speaker_eq_process(&frame[0][0], FRAME);
        for (int i = 0; i < FRAME; i++) {
            const double y = frame[0][i];
            const double bend = fabs(y - 2 * last[1] + last[0]);
            if (n > 0) {
                worst = bend > worst ? bend : worst;
            }
            last[0] = last[1];
            last[1] = y;
        }
    }
    const double sine_bend = 2 * amplitude * w * w;     /* of a +6 dB sine */
    CHECK(worst < 4 * sine_bend, "step of %.1f x the sine's own curvature", worst / sine_bend);

    speaker_eq_status_t status;
    speaker_eq_read_status(&status);
    CHECK(status.state == SPEAKER_EQ_STATE_OFF, "state %d", status.state);
}

static void test_off_again_is_bit_exact(void)
{
    speaker_eq_init();
    const filter_t f = { SPEAKER_EQ_FILTER_PEAK, 1000, 12, 1 };
    set(12, -6, &f, 1);
    measure(1000, 1.0);
    set(0, 0, NULL, 0);
    for (int n = 0; n < 100; n++) {
        for (int i = 0; i < FRAME; i++) {
            frame[0][i] = frame[1][i] = n * FRAME + i + 1;     /* lost when the samples lose their low bits */
        }
        speaker_eq_process(&frame[0][0], FRAME);
    }
    CHECK(frame[0][FRAME - 1] == 100 * FRAME - SPEAKER_EQ_BLOCK, "got %d", (int) frame[0][FRAME - 1]);
}

static void test_validation(void)
{
    speaker_eq_init();
    uint8_t good[SPEAKER_EQ_CONFIG_BYTES], c[SPEAKER_EQ_CONFIG_BYTES], got[SPEAKER_EQ_CONFIG_BYTES];
    const filter_t f = { SPEAKER_EQ_FILTER_PEAK, 1000, 3, 1 };
    make_config(good, 2, -1, &f, 1);
    CHECK(speaker_eq_set_config(good) == SPEAKER_EQ_OK, "good config");

    const struct { int at; uint8_t value; } bad[] = {
        { 0, 2 }, { 1, 25 }, { 1, (uint8_t) -49 }, { 2, 25 }, { 3, 1 },
        { 4, SPEAKER_EQ_FILTER_COUNT }, { 6, 0xFF }, { 8, 0x7F }, { 8, 0x80 }, { 10, 0xFF },
        { 4, SPEAKER_EQ_FILTER_HIGH_PASS },     /* has no gain */
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        memcpy(c, good, sizeof(c));
        c[bad[i].at] = bad[i].value;
        CHECK(speaker_eq_set_config(c) == SPEAKER_EQ_ERR_INVALID, "bad config %u accepted", i);
    }

    filter_t loud[4];
    for (int i = 0; i < 4; i++) {
        loud[i] = (filter_t) { SPEAKER_EQ_FILTER_PEAK, 1000, 12, 10 };
    }
    CHECK(set(0, -1, loud, 4) == SPEAKER_EQ_ERR_GAIN, "+48 dB accepted");
    CHECK(set(0, -1, loud, 1) == SPEAKER_EQ_OK, "+12 dB rejected");
    CHECK(speaker_eq_set_config(good) == SPEAKER_EQ_OK, "good config");
    CHECK(set(0, -1, loud, 4) == SPEAKER_EQ_ERR_GAIN, "+48 dB accepted");
    speaker_eq_get_config(got);
    CHECK(memcmp(got, good, sizeof(got)) == 0, "a rejected config replaced the last one");
}

static void test_overload(void)
{
    speaker_eq_init();
    speaker_eq_status_t status;
    const filter_t f = { SPEAKER_EQ_FILTER_PEAK, 1000, 6, 1 };
    set(0, 0, &f, 1);
    memset(frame, 0, sizeof(frame));
    const uint32_t times[] = { 9000, 9000, 1000, 9000, 9000 };
    for (int i = 0; i < 5; i++) {
        speaker_eq_process(&frame[0][0], FRAME);
        speaker_eq_account_time(times[i]);
    }
    speaker_eq_process(&frame[0][0], FRAME);
    speaker_eq_read_status(&status);
    CHECK(status.state == SPEAKER_EQ_STATE_ACTIVE, "tripped without 3 slow frames in a row");
    CHECK(status.max_time_us == 9000, "max %u", status.max_time_us);
    speaker_eq_account_time(9000);
    check_gain(1000, 0, 0.01);
    speaker_eq_read_status(&status);
    CHECK(status.state == SPEAKER_EQ_STATE_OVERLOAD, "state %d", status.state);
    set(0, 0, &f, 1);
    check_gain(1000, 6, 0.01);
}

/* The profiles of the ESPHome config must be accepted, with both tone controls at their maximum */
static void test_presets(void)
{
    speaker_eq_init();
    const filter_t black[] = {
        { SPEAKER_EQ_FILTER_HIGH_PASS, 60, 0, 1 },      { SPEAKER_EQ_FILTER_PEAK, 138, -3, 1.93 },
        { SPEAKER_EQ_FILTER_PEAK, 1600, -4.5, 4 },      { SPEAKER_EQ_FILTER_PEAK, 3455, -8, 2.66 },
        { SPEAKER_EQ_FILTER_PEAK, 13700, -10, 1 },      { SPEAKER_EQ_FILTER_PEAK, 5700, 7, 3.42 },
        { SPEAKER_EQ_FILTER_LOW_SHELF, 200, 6, 0.71 },  { SPEAKER_EQ_FILTER_HIGH_SHELF, 4000, 6, 0.71 },
    };
    const filter_t red[] = {
        { SPEAKER_EQ_FILTER_HIGH_PASS, 66, 0, 1 },      { SPEAKER_EQ_FILTER_PEAK, 850, -4.6, 0.7 },
        { SPEAKER_EQ_FILTER_PEAK, 2000, -4.9, 1 },      { SPEAKER_EQ_FILTER_PEAK, 2800, -5, 3 },
        { SPEAKER_EQ_FILTER_PEAK, 8000, -2, 1 },        { SPEAKER_EQ_FILTER_PEAK, 5000, 4, 1 },
        { SPEAKER_EQ_FILTER_LOW_SHELF, 200, 6, 0.71 },  { SPEAKER_EQ_FILTER_HIGH_SHELF, 4000, 6, 0.71 },
    };
    CHECK(set(8, -1, black, 8) == SPEAKER_EQ_OK, "black");
    CHECK(set(5, -1, red, 8) == SPEAKER_EQ_OK, "red");
}

int main(void)
{
    test_off_is_a_bit_exact_delay();
    test_filters();
    test_limiter();
    test_channels_are_separate();
    test_switching_does_not_click();
    test_off_again_is_bit_exact();
    test_validation();
    test_overload();
    test_presets();
    printf(failures ? "%d checks failed\n" : "all passed\n", failures);
    return failures != 0;
}
