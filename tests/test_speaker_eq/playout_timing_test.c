/*
 * Runs the speaker task against a simulated I2S clock: the DAC plays a sample
 * per tick from the start and gaps show up as underruns. RESERVE comes from
 * the firmware's app_conf.h.
 */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>

#include "audio/speaker_eq.h"
#include "speaker_pipeline.h"

#define BLOCKS 2000

uint32_t stage_stats_start(void);

static jmp_buf done;
static long now;            /* in 48 kHz samples */
static long queue_end;      /* when the DAC runs out of samples */
static long blocks_in, blocks_out;
static long underruns, latency;
static long max_busy;

uint32_t stage_stats_start(void) { return (uint32_t) now; }
void speaker_eq_account_time(uint32_t us) { (void) us; }

/* First blocks are fast, as with the equalizer off, later ones take up to max_busy */
void speaker_eq_process(int32_t *samples, size_t frame_count)
{
    (void) samples;
    (void) frame_count;
    now += blocks_in < 100 ? 5 : rand() % (max_busy + 1);
}

void speaker_pipeline_input(void *app, int32_t *samples, size_t frame_count)
{
    (void) app;
    (void) samples;
    if (blocks_in == BLOCKS) {
        longjmp(done, 1);
    }
    blocks_in++;
    const long ready = blocks_in * (long) frame_count;
    now = now > ready ? now : ready;
}

static void queue(size_t frame_count)
{
    if (queue_end < now) {
        underruns += blocks_out > 0;
        queue_end = now;
    }
    queue_end += (long) frame_count;
}

void speaker_pipeline_prefill(void *app)
{
    (void) app;
    queue(RESERVE);
}

void speaker_pipeline_output(void *app, const int32_t *samples, size_t frame_count)
{
    (void) app;
    (void) samples;
    queue(frame_count);
    blocks_out++;
    latency = queue_end - blocks_out * (long) frame_count;     /* from the input of a sample to its output */
}

int main(int argc, char **argv)
{
    max_busy = argc > 1 ? atol(argv[1]) : 0;
    if (setjmp(done) == 0) {
        speaker_pipeline_init(NULL, NULL);
    }
    printf("%ld %ld\n", underruns, latency);
    return 0;
}
