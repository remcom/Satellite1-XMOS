# Voice pipeline simulation

`tests/sim_voice` runs simulated rooms through a host build of the voice
pipeline, to compare firmware configurations before trying them on hardware.
It was used to decide which of the wake word and voice changes proposed in
November 2026 to adopt. The method and its limits come first; the numbers
follow.

## What is simulated

- **The DSP is the firmware's own code**, compiled for the host: the
  lib_voice AEC, IC and NS, lib_xcore_math's portable C kernels, and the
  firmware's DOA, mic front end, beamformer, high-pass, VNR hold and echo
  gate (`satellite-xmos-firmware/src/audio`). `sim_pipeline.c` calls them in
  the order `audio_pipeline_t1.c` and `audio_pipeline_t0.c` do.
- **Room**: a 6 x 5 x 2.7 m shoebox, RT60 ~0.39 s, image source method,
  high-passed at 60 Hz as in Allen & Berkley. The four mics sit on a 7.1 cm
  ring (N, S, E, W); the speaker is 4 cm below its centre.
- **Signals**: the talker and the "TV" are the recorded numbers in
  `satellite-xmos-firmware/filesystem_support` (English and Mandarin). Music is
  synthetic stereo, three panned instruments and percussion with the panning
  redrawn every 3 s. Noise comes from three far pink noise sources, plus a fan
  (pink noise with a 120 Hz hum) in some scenes, plus mic self noise. The
  speaker has a soft saturation (tanh), so the echo is not perfectly linear.
- **Levels** at the mics: talker -50 dBFS RMS while talking, TV -54..-60, music
  echo -36..-24, room noise -68..-58.
- **Metrics**:
  - *ERLE*: AEC input over output energy, while only the speaker plays.
  - *SNR* of the talker on channel 1 (the wake word channel), by phase
    inversion (Hagerman & Olofsson 2004). Each configuration runs twice, the
    second time with the talker's polarity inverted. The talker at the output
    is half the difference of the two outputs; noise, echo and TV are half the
    sum. Linear filtering of the talker (the beam, the IC filter) therefore
    does not count against it, but the NS's spectral changes are not
    penalised either. The inverted run replays the steering (beam azimuth,
    AUTO_PAIR mic) of the first run: left to its own DOA it steered
    differently in most frames of the BEAM runs, so the two outputs went
    through different beams. Results before this fix moved by up to 0.05 dB.
  - *DOA*: results per wake word, and how far from the talker the beam
    pointed after each wake word.

## What is not simulated

- **Wake word detection.** No microWakeWord model runs here. The SNR on
  channel 1 is a proxy; it says nothing about how the model reacts to NS
  artefacts, so the `CH1_TAP` choice is left to tests on hardware.
- **The microphone path**: the PDM decimation filters of lib_mic_array.
- **VNR**: the IC is driven by an oracle (the frame's true speech-to-noise
  ratio through a sigmoid, two frames late), not by the VNR model.
- **AGC**, the 48 kHz resamplers, I2S and SPI.
- **Real acoustics**: the device housing, a speaker that is not centred,
  furniture, moving talkers. With the speaker centred, the echo reaches all
  four mics almost equally, which flatters any steering-related echo effect.
- **CPU and memory**: measured with the XTC build (below), not here.

## Reproducing

```sh
tests/sim_voice/build.sh /tmp/sim                      # builds sim_voice
/tmp/sim/sim_voice satellite-xmos-firmware/filesystem_support all /tmp/sim/csv > /tmp/sim/all.jsonl
```

Or one scenario at a time (`aec_ref`, `aec_ref_doubletalk`, `ref_mix`,
`mic_mode`, `doa_playback`, `doa_music_only`, `ic_reset`, `steer_playback`,
`tap`, `ic_check`), each into `<name>.jsonl`, then
`python3 tests/sim_voice/summarize.py <dir>` for the tables below. A full run
takes ~15 minutes on 11 cores with the scenarios in parallel.
`tests/sim_voice/test_sim_voice.py` is a ~20 s pytest smoke check of the two
main results.

## Decisions

| Change | Simulated effect | Decision |
|---|---|---|
| One (mono) AEC reference in the 2-mic build, instead of L and R | ERLE 11-18 dB -> 27-31 dB; ch1 SNR during double talk +6.5..+12.4 dB; tile 1 RAM -92.9 KB | Adopted (default) |
| `AUDIO_SERVICER_CMD_REF_MIX`: reference mixed like the speaker plays | Speaker on the left channel: ERLE 7-10 dB -> 27-30 dB | Adopted; the host must set it to match the TAS2780 channel |
| aec4: DOA after the AEC, echo gate instead of the playback gate | Wake words over music located: beam on the talker for 19 of 24 wake words instead of 0; no steering at the speaker with music alone; command SNR on ch1 mean +0.6 dB (-2.1..+2.5), wake words -0.2 dB | Adopted. CPU: see [AEC stage time](#aec-stage-time) |
| Clear the IC filter on every re-steer | -0.6..+2.2 dB without music (table below); -0.3..-2.7 dB in all 8 music scenes of `doa_playback` (run once with it on) | Not adopted |
| IC hold by direction (BEAM) | +1.8 dB on wake words over a TV, no change elsewhere, see [IC hold by direction](#ic-hold-by-direction-ic_dir_hold) | Adopted as an option, off by default |
| BEAM as the default mic mode | November 2026: -0.6..+0.5 dB against PAIR_EW. Since the DOA locates wake words past a TV or fan: +0.7..+0.9 dB with a TV, +5.4..+5.8 dB with a fan, see [BEAM against PAIR_EW](#beam-against-pair_ew-december-2026) | Reopened: worth making the default once confirmed on hardware |
| Soft limiter and XMOS gain on ch1 | Fewer full scale samples, same distortion against the unclipped signal; +4.9 KB RAM on tile 0 | Not adopted |
| aec4 to avoid AEC re-convergence after a 2-mic re-steer | No ERLE difference after a re-steer (centred speaker) | No change needed; to check on hardware |

The existing IC fast hold (`AUDIO_SERVICER_CMD_IC_FAST_HOLD`, on by default)
is confirmed: it raises the ch1 SNR of wake words by 1.3..2.8 dB in pair and
beam modes.

### AEC stage time

Time of the tile 1 AEC stage (AEC, DOA, mic front end in `BEAM`, mic gain) per
15 ms frame, by `AEC_MODE`. Measured in `xsim` (XTC 15.3.1, 600 MHz, 2026-12-22)
with a bare-metal bench that calls the same functions with the reference active
and the DOA running on every frame. Not yet measured on hardware.

| Hardware threads busy on the tile | `AEC_MODE` `0` | `AEC_MODE` `1` |
|---|---|---|
| Up to 5 (each thread at full speed) | 6.3 ms (42%) | 10.0 ms (67%) |
| All 8, all the time | 10.1 ms (67%) | 16.1 ms (107%) |

So mode `1` fits unless more than ~7 of the 8 threads are busy on average while
the stage runs. The bench has no interrupts, task switches or re-steering
crossfade. On a device, read `STAGE_STATS_T1_AEC` with the stats servicer: the
maximum should stay well below 15000 us in mode `1`, with music playing.

## lib_mic_array 7.2.0: handing over a frame

xsim, 8 busy threads, PDM words fed at 3.072 MHz x 8 mics, 4 mics out, 240
samples a frame. Since 6.0.0 the PDM interrupt waits one block (62.5 us) for
the mic array thread instead of two.

| frame transfer | dropped PDM blocks |
|---|---|
| lib_mic_array's own (every sample through the channel) | 1 per frame |
| pointer to a double buffer (`mic_array_vanilla.cpp`) | 0 |

Each of the four mic inputs was checked to reach its own channel (N, S, E, W).

## Build sizes (XTC 15.3.1, tile 1 / tile 0 bytes)

| Variant | develop | this change |
|---|---|---|
| fixed_delay | 500,460 / 424,668 | 407,588 / 424,668 |
| aec4 | 508,108 / 424,668 | 508,340 / 424,668 |

## lib_voice 2.0.0 against fwk_voice 0.8.0

The move from fwk_voice 0.8.0 to lib_voice 2.0.0 (with lib_xcore_math 3.0.1
and xmos-ai-tools 1.4.5), every scenario run with both. The firmware keeps
the fwk_voice behaviour where lib_voice changed an interface: the AGC still
gets the smoothed VNR of the IC output, and the IC fast hold still feeds
`ic_adapt()`.

| | fwk_voice 0.8.0 | lib_voice 2.0.0 |
|---|---|---|
| ERLE 2x1, mean of 3 seeds (worst 10%) | 29.6 (27.2) dB | 29.2 (26.4) dB |
| ERLE aec4 4x1 (worst 10%) | 29.5 (27.3) dB | 29.3 (26.8) dB |
| ch1 SNR, double talk, 2x1 | 14.5 dB | 13.8 dB |
| ERLE 2x2 (not used) | 14.7 dB | 12.5 dB |
| aec4 post-AEC DOA, 8 music scenes: beam error after a wake word | 17.7 deg | 24.7 deg (one scene +49, the others -2..+4) |
| aec4 post-AEC DOA: ch1 wake word / command SNR | 15.9 / 16.4 dB | 15.4 / 15.9 dB (that scene -6.9 / -4.8) |
| Command SNR after a re-steer during playback, 2x1 / aec4 | 15.6 / 18.0 dB | 15.8 / 18.7 dB |
| ERLE with a reference that does not match the speaker (`ref_mix` downmix), 2x1 | 8.3 dB | 7.3 dB |
| IC, NS, mic modes, taps | | within 0.1 dB |

The AEC loses a few tenths of a dB on average and up to 1.4 dB in its worst
frames. A likely cause, not confirmed, is that lib_voice 2.0.0 stores the
adaptive filter as 16-bit time-domain taps. The DOA result rests on one
scene and needs checking on hardware, as does all of this.

| Variant, tile 0 / tile 1 bytes (XTC 15.3.1) | fwk_voice 0.8.0 | lib_voice 2.0.0 |
|---|---|---|
| fixed_delay | 424,668 / 407,588 | 397,676 / 368,052 |
| bypass | 382,876 / 384,252 | 355,372 / 334,700 |
| aec4 | 424,668 / 508,340 | 397,676 / 421,996 |

## BEAM against PAIR_EW, December 2026

Run on 2026-12-30 with the firmware's DOA and wake rule as adopted
[below](#why-the-wake-word-steering-picks-the-interferer) and lib_voice 2.0.0.
Nine scenes per kind of noise: the three of `beam_tv` and `beam_noise`, and
those three again with the talker turned by 35 and 70 degrees, the TV by 80
and 160 degrees (the fan stays), and other seeds (`SIM_SCENE_SET=1`, `2`). ch1 SNR in dB, mean of the
nine:

| noise | what | PAIR_EW (default) | BEAM | BEAM better in | worst scene |
|---|---|---|---|---|---|
| TV | first wake word | 3.0 | 3.1 | 5 of 9 | -0.9 |
| TV | later wake words | 3.5 | **4.4** | 8 of 9 | -0.1 |
| TV | commands | 3.7 | **4.5** | 8 of 9 | 0.0 |
| noise + fan | first wake word | 6.1 | **10.7** | 9 of 9 | +2.2 |
| noise + fan | later wake words | 6.5 | **12.2** | 9 of 9 | +2.4 |
| noise + fan | commands | 6.7 | **12.1** | 9 of 9 | +2.4 |

The decision against BEAM as the default was made before the DOA changes and
no longer holds in the simulator. Not covered: the device housing, moving
talkers and the real VNR. During playback `AEC_MODE` 0 pauses the DOA, so a
wake word over music only steers the beam in `AEC_MODE` 1.

### Interference canceller length

`IC_FILTER_PHASES` (15 ms each, 10 by default) in BEAM, mean of the three
scenes of each scenario, ch1 SNR in dB, wake words / commands:

| phases | `beam_tv` | `beam_noise` |
|---|---|---|
| 4 | 4.2 / 4.5 | 11.5 / 11.6 |
| 6 | 4.2 / 4.5 | 11.8 / 11.9 |
| **10** | 4.2 / 4.5 | 12.0 / 11.9 |
| 15 | 4.2 / 4.5 | 12.0 / 11.7 |

No reason to change it. The TV column does not move because the IC hardly
adapts there: it stops adapting while the VNR is above 0.5, and a TV that
talks counts as speech (the oracle VNR here counts it so by design). Against
a TV, BEAM is therefore little more than its delay-and-sum beam.

### IC hold by direction (`IC_DIR_HOLD`)

In the firmware, off by default (`AUDIO_SERVICER_CMD_IC_DIR_HOLD`), code in
`audio/dir_hold.c`. In BEAM the blocking beam cancels the talker and passes
the TV, so the ratio of the target beam's energy to the blocking beam's tells
them apart where the VNR cannot. The IC adapts despite a high VNR when

- the beam points at the last located wake word and only wake words move it,
- the target beam is less than 4 dB above the blocking beam, both without
  their steady noise, and the blocking beam is at least twice its noise,
- and that held for at least half of the last ~3 s of speech.

Nine scenes each, ch1 SNR in dB, mean without / with the direction hold:

| scenario | first wake word | later wake words | commands |
|---|---|---|---|
| `beam_tv`: TV | 3.1 / 3.1 | 4.4 / **6.2** | 4.5 / 4.7 |
| `beam_noise`: noise + fan | 10.7 / 10.7 | 12.2 / 12.2 | 12.1 / 12.1 |
| `beam_tv_fan`: TV + fan | 2.9 / 2.9 | 4.1 / 4.1 | 4.2 / 4.2 |
| `beam_quiet`: quiet room | 22.2 / 22.2 | 24.3 / 24.3 | 24.6 / 24.6 |
| `beam_chat`: talker chats before the first wake word | 22.8 / 22.8 | 23.9 / 23.9 | 24.2 / 24.2 |

Over a TV all 9 scenes gain on wake words (at least 0.2 dB) and 7 of 9 on
commands (worst -0.8 dB). With mismatched mics (`ds_mm`,
`ds_dir_mm`) wake words gain 1.6 dB (9 of 9) and commands lose 0.1 dB. No other scenario changes by more than 0.1 dB.

What each condition is for:

- Without taking out the steady noise, an earlier prototype lost 3 dB in
  `beam_noise`: the fan lifts the blocking beam while the talker speaks, and
  the IC learned to cancel the talker.
- Without the wake word condition, one `beam_chat` scene lost 8.8 dB on the
  first wake word: the talker chatted outside the beam and was taken for a TV.
  The same can still happen after a wake word, to someone who talks for
  seconds from another place and then says the wake word there.
- A TV with a fan gains nothing: the TV rarely stands out of the noise enough.
  Lowering the factor of two to 1.3, or the share as well, made some scenes
  up to 1.0 dB worse.

It takes 69 us of the 15 ms frame on tile 0 (xsim, idle tile). Off by default
because the VNR here is an oracle and the mics have no housing around them:
listen to it on a device first.

Reproduce with `SIM_PROTO_CFG=ds` and `ds_dir`, for the nine scenes with
`SIM_SCENE_SET=0`, `1` and `2`.

## Prototype: superdirective beam and speech-aware steering

Simulator only (`tests/sim_voice/sim_sdbeam.c`, `sim_pipeline.c`), not in
the firmware. Scenarios `beam_pattern`, `beam_tv` and `beam_noise`; one
configuration per process with `SIM_PROTO_CFG=<label>`.

- **Superdirective beam** (`sd<N>`): an STFT MVDR beam against diffuse noise,
  with the white noise gain kept at or above -N dB, in place of the
  delay-and-sum target beam. Same blocking beam, same IC after it.
  Directivity 6-7 dB from 500 Hz to 6 kHz (`beam_pattern`), against 0.4 dB
  at 500 Hz and 1.5 dB at 1 kHz for delay-and-sum.
- **DOA VNR gate** (`_gate`): the DOA only takes frames the VNR rates as
  speech.
- **Beam selection** (`_sel`): outside a conversation the beam points at the
  one of 6 fixed superdirective beams (60 degrees apart) whose speech-band
  power has just risen most above its own ~7.5 s average, so a source that
  talks all the time does not pull it. `_selwake`: the wake word keeps that
  beam instead of steering at the DOA wake word direction.
- **Mic mismatch** (`_mm`): gains +-0.9 dB, low frequency roll-off 50-100 Hz.

Mean of 3 scenes each, ch1 SNR in dB (second and third wake words, all
commands), and how far the beam pointed from the talker (degrees) during the
three wake words and the commands after them:

| cfg | TV: wake | TV: cmd | TV: beam err wake / cmd | noise+fan: wake | noise+fan: cmd | noise+fan: beam err wake / cmd |
|---|---|---|---|---|---|---|
| pair_ew (default) | 3.3 | 3.7 | - | 6.5 | 6.6 | - |
| ds (BEAM today) | 3.4 | 3.5 | 133 / 159 | 6.8 | 7.0 | 113 / 113 |
| sd6 | -1.2 | -1.4 | 133 / 159 | 3.9 | 4.0 | 113 / 113 |
| sd6_gate | -1.3 | -1.4 | 134 / 159 | 7.5 | 8.2 | 83 / 54 |
| ds_sel | 3.9 | 3.4 | 55 / 162 | 9.9 | 6.5 | 45 / 112 |
| sd6_sel | 3.7 | -1.6 | 45 / 162 | 9.3 | 4.1 | 40 / 113 |
| **ds_selwake** | **3.9** | **4.1** | 55 / 77 | **10.0** | **10.0** | 45 / 90 |
| sd6_selwake | 3.7 | 3.4 | 45 / 83 | 9.3 | 9.3 | 40 / 70 |
| sd10_selwake | 4.0 | 3.8 | 52 / 83 | 9.1 | 8.9 | 41 / 63 |
| ds_mm | 3.4 | 3.5 | | 7.1 | 7.5 | |
| sd6_mm | -0.4 | -0.4 | | 6.0 | 5.8 | |
| sd6_selwake_mm | 3.4 | 3.8 | | 9.5 | 8.9 | |

- **The steering, not the beam, is what limits BEAM today.** The DOA wake
  word steering points the beam at the TV (TV scenes) or the fan (noise
  scenes) after the first wake word: 110-170 degrees off the talker for the
  rest of the scene. The talker is 4 dB (TV) and 8 dB (fan) louder.
- **Beam selection by onset** points the beam within ~50 degrees of the
  talker during wake words (6 beams, so up to 30 degrees is the grid).
  Keeping that beam through the request (`ds_selwake`) gives +0.4..+0.7 dB
  (TV) and +3.0..+3.5 dB (noise) on ch1 against PAIR_EW and today's BEAM.
- **The VNR gate on the DOA** helps against non-speech (the fan: commands
  +4 dB with the superdirective beam), not against a TV, which is speech.
  The VNR here is an oracle that counts the TV as speech, as the real one
  would.
- **The superdirective beam does not beat delay-and-sum here**, even when
  both point the same way (`ds_selwake` against `sd6_selwake`: -0.2 to
  -0.7 dB). The IC after the beam already cancels much of what its
  directivity would; steering errors of 30-60 degrees cost a narrower beam
  more; and pointed the wrong way (`sd6`) it is 4.5 dB worse. The mismatch
  runs did not come out worse, but the mismatch model's 50-100 Hz roll-off
  also cuts the fan's 120 Hz hum, so they are no clean test of it.

Not simulated: a TV with long pauses (each restart is an onset the
selection could follow), moving talkers, the device housing, and the real
VNR (the selection and the gate used the oracle).

### Why the wake word steering picks the interferer

Diagnostic scenarios `wake_trace` (per frame CSV of the firmware DOA, each
source's DOA on its own, and DOA variants, into the csv dir) and
`doa_reverb`. The variants are a float copy of `doa.c`
(`tests/sim_voice/sim_doa_exp.c`); the unchanged copy reproduces the
firmware's results frame for frame. Wake word directions below come from
running the `wake_direction()` rule of `mic_frontend.c` on each variant's
results.

Each source on its own is located to within 2-9 degrees (median). In the
mix, two things go wrong:

1. **The DOA reports the interferer while the talker is louder.** In frames
   where the talker is over 3 dB louder than everything else, the firmware
   DOA points at the talker in 43% (TV) and 10% (fan) of them, and at the
   interferer in 21% and 74%. PHAT gives every bin the same weight, so the
   bins between speech harmonics and above its formants, where the fan or
   TV is stronger, outvote the talker. And the 0.95 smoothing (~300 ms)
   carries the TV, which never stops, into the start of the wake word.
2. **The wake word rule favours whatever is always there.** Its 1.5 s
   window holds ~0.4 s of TV from before the wake word and the 300 ms until
   detection, and the novelty penalty for a direction the idle speech came
   from tops out at half the score. A TV with twice the DOA results in the
   window still wins.

| DOA | wake rule | TV: wakes within 45 deg / 9 (mean err) | fan: within 45 deg / 9 | reverb: within 45 deg / 27 |
|---|---|---|---|---|
| firmware | firmware | 0 (161) | 1 (112) | 25 (23) |
| firmware | changed (below) | 2 (124) | 1 (162) | 26 (18) |
| noise CSD subtraction, smoothing 0.95 | changed | 1 (139) | 9 (14) | 26 (9) |
| noise CSD subtraction, smoothing 0.85 | changed | 6 (51) | 9 (16) | 27 (8) |
| **noise CSD subtraction, smoothing 0.7** | **changed** | **8 (24)** | **9 (15)** | **27 (9)** |

- **Noise CSD subtraction**: the cross spectrum of each mic pair is averaged
  (~0.5 s) over the frames the DOA does not count as speech, and subtracted
  from each frame's cross spectrum before the PHAT normalisation; each bin is
  then weighted by its power over the averaged noise power (0 at the noise,
  1 at 10 dB over it). This removes a steady source (fan, hood, hum), not a
  TV. On its own it fixes the fan: 91% of talker-dominated frames point at
  the talker.
- **Changed wake rule**: the last 300 ms before the wake word is reported
  are left out (a new MIC_FRONTEND_WAKE_LATENCY_FRAMES of 20, the detection latency),
  the window is ~1 s (70 frames), and the novelty penalty is the full idle
  share (MIC_FRONTEND_WAKE_NOVELTY 1.0).
- **Smoothing 0.7** makes each result less exact in a live room (lone
  talker, beta 0.92: 48% of results within 30 degrees against 62% for the
  firmware), but the wake rule votes over ~50 results and still finds the
  talker (27/27 in reverb).
- Still wrong: the first wake word of one scene (4 s of idle history, too
  little for the novelty) and the scene with the TV straight opposite the
  talker (180 degrees, where the mixed pair delays cancel).

**Adopted in the firmware** (`doa.c`, `mic_frontend.c`): the noise CSD
subtraction, DOA_SMOOTHING 0.7, and the changed wake rule, with one
addition: when no group ranks above zero (one person who talks from the
same place all day holds all the idle speech) the largest group wins. RAM:
tile 1 +2 KB. Simulated ch1 SNR, mean of 3 scenes (`beam_tv`,
`beam_noise`), against the firmware before:

| cfg | TV: wake | TV: cmd | noise+fan: wake | noise+fan: cmd | beam err wake / cmd, TV | noise+fan |
|---|---|---|---|---|---|---|
| pair_ew (default, unchanged) | 3.3 | 3.7 | 6.5 | 6.6 | - | - |
| BEAM before | 3.4 | 3.5 | 6.8 | 7.0 | 132 / 159 | 113 / 113 |
| **BEAM now** | **4.2** | **4.5** | **12.0** | **11.9** | 52 / 24 | 42 / 13 |
| BEAM, DOA_SMOOTHING 0.85 | 4.1 | 4.3 | 12.2 | 11.9 | 61 / 45 | 40 / 14 |
| onset beam selection (prototype) | 3.9 | 4.1 | 10.0 | 10.0 | 55 / 77 | 45 / 90 |

The wake word beam error includes the first wake word of each scene, said
before any steering. The other scenarios against the firmware before:

- `mic_mode`, BEAM: wake +0.4..+1.0 dB, commands +0.6..+1.2 dB.
  AUTO_PAIR: +0.1..+0.4 dB in two scenes, -0.9 dB (wake) and -0.7 dB
  (commands) with the talker at 150 degrees.
- `ic_reset`: BEAM commands +0.4..+5.0 dB (wake words -1.8 dB with the
  talker at 300 degrees); AUTO_PAIR commands +1.7 dB at 120 degrees, -1.5 and -0.4 dB at
  210 and 300 degrees. A pair is picked by the 90 degree sector the wake word falls in,
  so a talker near a sector edge (210 degrees) flips with small changes of
  the estimate.
- `doa_playback` (aec4, DOA after the AEC): wake words +0.2..+7.8 dB,
  commands +0.2..+4.3 dB.
- `steer_playback`: aec4 commands -1.4 dB in one of three scenes.


## Results
### Mono AEC reference: stereo music, mono speaker

| seed | ERLE 2x2 mean | ERLE 2x2 worst 10% | ERLE 2x1 mean | ERLE 2x1 worst 10% | ERLE aec4 4x1 mean |
|---|---|---|---|---|---|
| 1 | 15.0 | 10.2 | 30.7 | 29.1 | 30.5 |
| 2 | 17.8 | 14.5 | 27.3 | 24.6 | 27.4 |
| 3 | 11.3 | 6.2 | 30.9 | 27.8 | 30.7 |


ch1 SNR of six utterances said over the music:

| seed | ch1 SNR 2x2 | ch1 SNR 2x1 | gain |
|---|---|---|---|
| 1 | 2.5 | 14.9 | 12.4 |
| 2 | 6.6 | 13.2 | 6.5 |
| 3 | 2.9 | 15.3 | 12.4 |


### Reference mix: TAS2780 set to the left channel

| seed | 2-mic, (L+R)/2 ref | 2-mic, L ref | aec4, (L+R)/2 ref | aec4, L ref |
|---|---|---|---|---|
| 1 | 9.7 | 28.7 | 9.8 | 28.8 |
| 2 | 6.9 | 26.6 | 6.6 | 26.5 |
| 3 | 8.3 | 29.9 | 8.3 | 29.7 |


### aec4: wake words over music, DOA before vs after the AEC

| music (echo dBFS) | talker az | DOA results/wake before | after | beam on talker (of 3) before | after | beam error before | after | cmd SNR before | after |
|---|---|---|---|---|---|---|---|---|---|
| -36 | 30 | 0.0 | 27.0 | 0 | 2 | 30.0 | 15.7 | 19.4 | 19.4 |
| -36 | 120 | 0.0 | 25.3 | 0 | 3 | 120.0 | 2.0 | 15.8 | 17.1 |
| -36 | 200 | 0.0 | 33.7 | 0 | 3 | 160.0 | 1.0 | 16.1 | 18.6 |
| -36 | 300 | 0.0 | 28.0 | 0 | 1 | 60.0 | 28.3 | 18.3 | 16.2 |
| -30 | 30 | 0.0 | 24.7 | 0 | 3 | 30.0 | 11.0 | 16.5 | 16.0 |
| -30 | 120 | 0.0 | 15.7 | 0 | 2 | 120.0 | 49.3 | 11.2 | 13.6 |
| -30 | 200 | 0.0 | 20.7 | 0 | 3 | 160.0 | 11.0 | 13.8 | 15.2 |
| -30 | 300 | 0.0 | 20.7 | 0 | 2 | 60.0 | 23.3 | 15.1 | 14.8 |


Mean command SNR change: +0.6 dB, wake word SNR change: -0.2 dB.


Music only, nobody talking (post-AEC DOA, steering on any speech):

| music (echo dBFS) | DOA results | frames | beam moves |
|---|---|---|---|
| -30 | 13 | 2000 | 0 |
| -24 | 0 | 2000 | 0 |


### Mic mode: talker with a TV, ch1 SNR

Re-run on 2026-12-30, after the DOA changes.

| build | talker az | TV az | wake PAIR_EW | wake AUTO_PAIR | wake BEAM | cmd PAIR_EW | cmd AUTO_PAIR | cmd BEAM |
|---|---|---|---|---|---|---|---|---|
| normal | 60 | 220 | 3.5 | 3.4 | 3.6 | 4.0 | 3.8 | 4.0 |
| aec4 | 60 | 220 | 3.5 | 3.4 | 3.6 | 4.0 | 3.8 | 4.0 |
| normal | 150 | 330 | 2.6 | 2.2 | 3.6 | 3.1 | 2.9 | 4.1 |
| aec4 | 150 | 330 | 2.6 | 2.2 | 3.6 | 3.1 | 2.9 | 4.1 |
| normal | 300 | 120 | 3.7 | 4.2 | 5.3 | 4.1 | 4.2 | 5.3 |
| aec4 | 300 | 120 | 3.7 | 4.2 | 5.3 | 4.1 | 4.2 | 5.3 |


### Experiment: clear the IC filter on every re-steer (not adopted)

| mode | build | talker az | 1st cmd keep | 1st cmd reset | cmds keep | cmds reset |
|---|---|---|---|---|---|---|
| beam | normal | 120 | 8.0 | 8.0 | 6.6 | 6.5 |
| beam | aec4 | 120 | 8.0 | 8.0 | 6.6 | 6.5 |
| auto_pair | normal | 120 | 5.7 | 7.9 | 6.8 | 8.2 |
| auto_pair | aec4 | 120 | 5.8 | 8.0 | 6.8 | 8.2 |
| beam | normal | 210 | 7.7 | 7.8 | 7.9 | 8.0 |
| beam | aec4 | 210 | 7.7 | 7.8 | 7.9 | 8.0 |
| auto_pair | normal | 210 | 8.8 | 8.2 | 8.6 | 8.5 |
| auto_pair | aec4 | 210 | 8.8 | 8.2 | 8.7 | 8.5 |
| beam | normal | 300 | 6.7 | 7.6 | 8.4 | 8.1 |
| beam | aec4 | 300 | 6.6 | 7.6 | 8.4 | 8.0 |
| auto_pair | normal | 300 | 7.7 | 7.7 | 8.1 | 8.1 |
| auto_pair | aec4 | 300 | 7.7 | 7.7 | 8.1 | 8.1 |


### Re-steering during playback: 2-mic vs aec4

| seed | talker az | ERLE after wake, 2-mic | ERLE after wake, aec4 |
|---|---|---|---|
| 1 | 150 | 18.9 | 19.0 |
| 2 | 210 | 18.9 | 19.1 |
| 3 | 270 | 19.2 | 19.1 |


### Wake word channel level (`level_sweep`, `level_jump`)

What the wake word engine gets: channel 1 times ESPHome's `gain_factor` 4,
with the default settings (PAIR_EW, AEC+IC+NS, mic gain 20 dB). Talker level
is the raw mic level while talking (-50 dBFS is the usual one of the other
scenarios); rms and peak of the second and third wake words in dBFS, and the
share of samples the x4 clips. Without the AGC, peaks over full scale are
what the x4 would have made of them before clipping.

| talker | fixed gain: rms / peak / clipped | wake word AGC: rms / peak / clipped | first wake word, AGC: rms / peak |
|---|---|---|---|
| -65 | -39.8 / -21.5 / 0% | -29.1 / -9.6 / 0% | -39.2 / -25.0 |
| -60 | -33.7 / -16.4 / 0% | -22.7 / -4.8 / 0% | -32.7 / -18.0 |
| -55 | -27.6 / -11.4 / 0% | -22.1 / -5.8 / 0% | -27.1 / -12.0 |
| -50 | -21.2 / -5.4 / 0% | -20.6 / -5.5 / 0% | -22.6 / -8.0 |
| -45 | -15.4 / +0.3 / 0.01% | -19.9 / -5.2 / 0% | -19.4 / -5.1 |
| -40 | -10.0 / +5.7 / 1.5% | -19.9 / -5.4 / 0% | -16.8 / -3.7 |
| -35 | -3.3 / +11.5 / 13% | -19.5 / -4.9 / 0% | -15.8 / -2.8 |
| -30 | +1.5 / +12.0 / 29% | -16.4 / -5.9 / 0% | -13.6 / -1.5 |
| -25 | +5.2 / +12.0 / 46% | -13.3 / -6.4 / 0% | -11.0 / -1.0 |

Quiet room (noise -68 dBFS), gain rise +0.1 dB a frame (the adopted +0.2 dB
gives -60: -28.1 instead of -30.9 dBFS in noise at -58 dBFS, the rest
within 0.5 dB). The fixed gain works between about -60 and -45 (clipping
from 5 dB above the usual level); the AGC keeps -60..-25 within 10 dB and
never clips. The SNR is the same either way: the AGC does not make soft
speech in noise any cleaner, and it does not raise frames the VNR does not
take for speech, so the first soft wake word after louder speech gets
little of it (`level_jump`: -62 dB after -50 dB, +2 dB). A loud wake word
right after a soft one is soft clipped instead of clipped (-36 dB after
-62 dB: 4.8% of samples clipped without the AGC, none with it, at 4 dB less
SNR from the soft clipping).

### Wake word channel tap (SNR only, no wake word model)

| noise dBFS | AEC+IC+NS | AEC+IC | AEC |
|---|---|---|---|
| -68 | 15.5 | 13.2 | 13.6 |
| -58 | 4.5 | 1.6 | 3.5 |


### IC fast hold (existing feature), ch1 SNR of the wake words

| mode | tap | fast hold off | fast hold on |
|---|---|---|---|
| pair_ew | ic | 3.1 | 5.8 |
| pair_ew | ns | 7.0 | 9.8 |
| beam | ic | 3.9 | 5.2 |
| beam | ns | 7.2 | 8.6 |
