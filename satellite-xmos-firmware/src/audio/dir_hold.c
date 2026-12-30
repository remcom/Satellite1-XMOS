#include <math.h>

#include "audio/dir_hold.h"

#define DIR_HOLD_ENERGY_MIN     1e-20f

void dir_hold_init(dir_hold_t *hold)
{
    hold->noise_target = 0.0f;
    hold->noise_block = 0.0f;
    hold->noise_frames = 0;
    hold->ratio_db = 0.0f;
    hold->share = 0.0f;
}

float dir_hold_energy(const int32_t *beam, size_t count)
{
    const float scale = 1.0f / 2147483648.0f;
    float sum = 0.0f;
    float prev = (float)beam[0] * scale;
    for (size_t i = 1; i < count; i++) {
        const float v = (float)beam[i] * scale;
        const float d = v - prev;
        sum += d * d;
        prev = v;
    }
    return sum / (float)count;
}

int dir_hold_update(dir_hold_t *hold, float target_energy, float block_energy, int speech)
{
    if (!speech) {
        const float b = 1.0f / (float)((hold->noise_frames < DIR_HOLD_NOISE_FRAMES) ? hold->noise_frames + 1
                                                                                    : DIR_HOLD_NOISE_FRAMES);
        hold->noise_target += b * (target_energy - hold->noise_target);
        hold->noise_block += b * (block_energy - hold->noise_block);
        if (hold->noise_frames < DIR_HOLD_NOISE_FRAMES) {
            hold->noise_frames++;
        }
        return 0;
    }

    const float target_net = fmaxf(target_energy - hold->noise_target, DIR_HOLD_ENERGY_MIN);
    const float block_net = fmaxf(block_energy - hold->noise_block, DIR_HOLD_ENERGY_MIN);
    const float ratio_db = 10.0f * log10f(target_net / block_net);
    hold->ratio_db = DIR_HOLD_RATIO_ALPHA * hold->ratio_db + (1.0f - DIR_HOLD_RATIO_ALPHA) * ratio_db;

    /* Nothing but steady noise in the blocking beam says nothing about who talks */
    if (block_energy <= hold->noise_block * DIR_HOLD_MIN_EXCESS + DIR_HOLD_ENERGY_MIN) {
        return 0;
    }
    const int interferer = ratio_db < DIR_HOLD_RATIO_DB && hold->ratio_db < DIR_HOLD_RATIO_DB;
    hold->share += ((interferer ? 1.0f : 0.0f) - hold->share) / (float)DIR_HOLD_SHARE_FRAMES;
    return interferer && hold->share >= DIR_HOLD_MIN_SHARE;
}
