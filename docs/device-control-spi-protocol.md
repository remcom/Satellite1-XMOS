# Device Control SPI Protocol

This document describes the SPI transport protocol implemented by the
device-control stack in this repository for `CONTROL_VERSION 0x11`.

Primary implementation references:

- `modules/fph/rtos_device_control/api/device_control_shared.h`
- `modules/fph/rtos_device_control/transport/spi/device_control_spi.c`
- `modules/fph/rtos_device_control/src/device_control.c`
- `modules/fph/rtos_device_control/src/resource_table.c`
- `modules/fph/rtos_device_control/host/control_host_support.h`
- `modules/fph/rtos_device_control/host/device_access_spi_rpi.c`

## Protocol Version

`CONTROL_VERSION` is `0x11`.

The protocol version is returned by reading `CONTROL_GET_VERSION` from
`CONTROL_SPECIAL_RESID`.

## Resource ID Quick Reference

| Resource ID | Symbol | Owner | Current Satellite1 registration |
| --- | --- | --- | --- |
| `0` | `CONTROL_SPECIAL_RESID` | Device-control core | Always handled specially |
| `200` | `LED_RING_SERVICER_RESID` | LED ring servicer | Registered when SPI device control is enabled and the WS2812 tile starts the servicer |
| `211` | `GPIO_CONTROLLER_RESOURCE_IN_A` | GPIO servicer | Registered by current Satellite1 board config |
| `212` | `GPIO_CONTROLLER_RESOURCE_IN_B` | GPIO servicer | Defined, but not registered by current Satellite1 board config |
| `221` | `GPIO_CONTROLLER_RESOURCE_OUT_A` | GPIO servicer | Defined, but not registered by current Satellite1 board config |
| `230` | `AUDIO_SERVICER_RESID` | Audio servicer | Registered when SPI device control is enabled; runs on the mic array tile |
| `240` | `DFU_CONTROLLER_SERVICER_RESID` | DFU servicer | Registered when SPI device control is enabled |
| `250` | `STATS_SERVICER_RESID` | Stats servicer | Registered when SPI device control is enabled; runs on tile 0 |

The current Satellite1 board config initializes two GPIO resource descriptors but
passes `1` to `gpio_servicer_init()`, so only `GPIO_CONTROLLER_RESOURCE_IN_A`
is registered.

## Command Encoding

- `resid`: 8-bit resource ID.
- `cmd`: 8-bit command ID.
- `payload_len`: 8-bit payload length in bytes.
- Command bit 7 (`0x80`) indicates a read command.
- Write command: `cmd & 0x80 == 0`.
- Read command: `cmd & 0x80 != 0`.

Helper macros are defined in `device_control_shared.h`:

- `IS_CONTROL_CMD_READ(c)`
- `CONTROL_CMD_SET_READ(c)`
- `CONTROL_CMD_SET_WRITE(c)`

## Request Wire Format

Each non-NOP request starts with a three-byte header.

| Byte offset | Field | Size |
| --- | --- | --- |
| `0` | `resid` | 1 byte |
| `1` | `cmd` | 1 byte |
| `2` | `payload_len` | 1 byte |
| `3..` | payload | `payload_len` bytes |

Transfer limits:

- Device SPI RX/TX transfer buffers are 256 bytes.
- Maximum framed payload is 253 bytes (`256 - 3`). A larger `payload_len` is
  rejected with `CONTROL_DATA_LENGTH_ERROR`.
- Read requests must have `payload_len >= 1`, because byte `0` of every read
  payload is the command status. A zero-length read is rejected with
  `CONTROL_DATA_LENGTH_ERROR`.
- The host helper `control_build_spi_data()` returns `3 + payload_len` bytes
  for writes.
- The host helper `control_build_spi_data()` returns 8 bytes for reads: the
  three-byte request header plus five zero padding bytes.

## NOP Transfers

A transfer whose first three bytes are all zero is a NOP, independent of
whether a read payload is pending in the SPI TX buffer:

```text
00 00 00
```

The NOP is recognized only when all three header bytes are present; transfers
shorter than three bytes remain malformed packets. A NOP is never dispatched to
`CONTROL_SPECIAL_RESID` (`0`) and does not update the device-control last-command
status.

The response already staged before the NOP is clocked during that NOP transfer.
After every NOP, the transport clears pending-read state and stages a fresh
successful status-only frame for the next transfer. Thus, a no-pending NOP drains
a write/status response, and a pending-read NOP consumes the currently clocked
read payload exactly once rather than re-arming it. Host code uses zero-filled
follow-up transfers to clock out data prepared after the previous command.

## Default Buffer Behavior

During startup and default-buffer handling, the first TX byte is preset to
`CONTROL_COMMAND_IGNORED_IN_DEVICE` (`7`).

The RPi SPI host code retries while the first returned byte equals
`CONTROL_COMMAND_IGNORED_IN_DEVICE`.

## Write Command Flow

1. Host sends `[resid, cmd(write), payload_len, payload...]`.
2. Device validates the resource and stores the requested command.
3. Device forwards the write payload to the matching servicer.
4. Device prepares a status-only response frame for a follow-up transfer.
5. Host performs a follow-up zero-filled transfer to read the status response.

## Read Command Flow

1. Host sends `[resid, cmd(read), payload_len, padding...]`.
2. Device validates the resource and stores the requested command.
3. Device forwards the read request to the matching handler.
4. Device prepares a payload-available response in the SPI TX buffer.
5. Host performs a follow-up zero-filled transfer to read the payload-available
   response.

Payload-available response frame:

| Byte offset | Field |
| --- | --- |
| `0` | `CONTROL_RET_STATUS_PAYLOAD_AVAIL` (`23`) |
| `1..` | Read payload prepared by the device-control read handler |

The follow-up transfer must clock at least `payload_len + 1` bytes to read the
payload-available marker and the complete read payload.

For servicer read commands, the response payload layout is defined by the
servicer callback. The GPIO read callback uses byte `0` as command status and
byte `1` as returned GPIO data.

## Status-Only Response Frame

When the SPI transport has no read payload to return, it prepares a status-only
frame:

| Byte offset | Field |
| --- | --- |
| `0` | Literal response length marker `1` |
| `1` | `control_ret_t` result of the command (see below) |
| `2..` | Device status buffer, then zero padding |

For a write, byte `1` is the result of executing the command: the servicer's
return value (e.g. `SERVICER_WRONG_PAYLOAD` for an out-of-range value), or
`CONTROL_DATA_LENGTH_ERROR` when the transfer carried fewer bytes than
`payload_len`. For a request that was not dispatched, it is the reason it was
rejected: `CONTROL_BAD_COMMAND` for an unknown resource, `CONTROL_DATA_LENGTH_ERROR`
for an over-limit length or a zero-length read, or `CONTROL_MALFORMED_PACKET` for
a transfer shorter than three bytes.

The device status buffer has `MAX_STATUS_BUFFER_LEN = 10` bytes. The GPIO
handler can update status-buffer slots with `device_control_set_resource_status()`.

After successful servicer registration, the SPI transport seeds the next TX
buffer with a status-only frame using `CONTROL_SUCCESS`. This gives the host a
valid "device alive" response before any command-specific response is staged.

Current Satellite1 status-buffer layout in status-only frames:

| SPI byte offset | Status-buffer index | Meaning |
| --- | --- | --- |
| `tx[2]` | `0` | Device-control ready flag: `1` means ready |
| `tx[3]` | `1` | `GPIO_CONTROLLER_RESOURCE_IN_A` status |
| `tx[4]` | `2` | `GPIO_CONTROLLER_RESOURCE_IN_B` status, when registered/updated |

GPIO `status_register` values are status-buffer indexes, not direct SPI byte
offsets. The SPI byte offset is `2 + status_register`. Because index `0` is now
reserved for the ready flag, GPIO status bytes appear one byte later on the SPI
wire than they did before the ready flag was introduced.

## Special Resource Commands

`CONTROL_SPECIAL_RESID` (`0`) is reserved by the device-control core.
Application servicers cannot register resource `0`.

Special resource reads return two-byte payloads: byte `0` is command status and
byte `1` is the requested value. On the SPI wire, the payload is returned after
the payload-available marker.

| Command | Encoded value | Direction | Payload length | Response |
| --- | --- | --- | --- | --- |
| `CONTROL_GET_VERSION` | `0x80` | Read | 2 bytes | `[23, CONTROL_SUCCESS, CONTROL_VERSION]` |
| `CONTROL_GET_LAST_COMMAND_STATUS` | `0x81` | Read | 2 bytes | `[23, CONTROL_SUCCESS, last_status]` |

Writes to `CONTROL_SPECIAL_RESID` are rejected with `CONTROL_BAD_COMMAND`.

## Status Codes

`control_ret_t` values are defined in `device_control_shared.h`.

| Name | Value | Meaning |
| --- | --- | --- |
| `CONTROL_SUCCESS` | 0 | Command handled successfully |
| `CONTROL_REGISTRATION_FAILED` | 1 | Servicer registration failed |
| `CONTROL_BAD_COMMAND` | 2 | Unsupported command or invalid command for resource |
| `CONTROL_DATA_LENGTH_ERROR` | 3 | Payload length mismatch |
| `CONTROL_OTHER_TRANSPORT_ERROR` | 4 | Transport-level error |
| `CONTROL_BAD_RESOURCE` | 5 | Resource not registered or invalid for command |
| `CONTROL_MALFORMED_PACKET` | 6 | Packet is too short or malformed |
| `CONTROL_COMMAND_IGNORED_IN_DEVICE` | 7 | Device is not ready or default buffer was used |
| `CONTROL_ERROR` | 8 | Generic error |

`CONTROL_RET_STATUS_PAYLOAD_AVAIL` (`23`) is an SPI transport marker, not a
`control_ret_t` error code. It indicates that bytes `1..` of the same SPI frame
contain a read payload.

Servicer-specific values start at `64`:

| Name | Value |
| --- | --- |
| `SERVICER_COMMAND_RETRY` | 64 |
| `SERVICER_WRONG_COMMAND_ID` | 65 |
| `SERVICER_WRONG_COMMAND_LEN` | 66 |
| `SERVICER_WRONG_PAYLOAD` | 67 |
| `SERVICER_QUEUE_FULL` | 68 |
| `SERVICER_SPECIAL_COMMAND_ALREADY_ONGOING` | 69 |
| `SERVICER_SPECIAL_COMMAND_BUFFER_OVERFLOW` | 70 |
| `SERVICER_RESOURCE_ERROR` | 71 |
| `SERVICER_SPECIAL_COMMAND_WRONG_ORDER` | 72 |
| `SERVICER_SPECIAL_COMMAND_BUF_SIZE_ERROR` | 73 |

## Firmware Servicers

This section lists the servicers started by current Satellite1 firmware when
`appconfDEVICE_CTRL_SPI` is enabled.

### GPIO Servicer

References:

- `satellite-xmos-firmware/src/gpio/gpio_servicer.h`
- `satellite-xmos-firmware/src/gpio/gpio_cmds.h`
- `satellite-xmos-firmware/src/gpio/gpio_servicer.c`
- `satellite-xmos-firmware/bsp_config/SATELLITE1/platform/platform_init.c`

Defined resources:

| Resource ID | Symbol | Current Satellite1 registration |
| --- | --- | --- |
| `211` | `GPIO_CONTROLLER_RESOURCE_IN_A` | Registered |
| `212` | `GPIO_CONTROLLER_RESOURCE_IN_B` | Not registered by current Satellite1 board config |
| `221` | `GPIO_CONTROLLER_RESOURCE_OUT_A` | Not registered by current Satellite1 board config |

Defined commands:

| Command | Encoded read value | Encoded write value | Direction | Payload length | Response |
| --- | --- | --- | --- | --- | --- |
| `GPIO_CONTROLLER_SERVICER_CMD_READ_PORT` (`0`) | `0x80` | N/A | Read | 2 bytes | `[23, status, port_value]` |
| `GPIO_CONTROLLER_SERVICER_CMD_WRITE_PORT` (`1`) | N/A | `0x01` | Write | 1 byte | Status-only frame |
| `GPIO_CONTROLLER_SERVICER_CMD_SET_PIN` (`2`) | N/A | `0x02` | Write | 2 bytes: pin, value | Status-only frame |

`GPIO_CONTROLLER_RESOURCE_IN_A` and `GPIO_CONTROLLER_RESOURCE_IN_B` reject write
commands with `CONTROL_BAD_RESOURCE`. `GPIO_CONTROLLER_RESOURCE_OUT_A` supports
write commands when registered by a board config.

### LED Ring Servicer

References:

- `satellite-xmos-firmware/src/led_ring/led_ring_servicer.h`
- `satellite-xmos-firmware/src/led_ring/led_ring_cmds.h`
- `satellite-xmos-firmware/src/led_ring/led_ring_servicer.c`
- `satellite-xmos-firmware/bsp_config/SATELLITE1/platform/driver_instances.h`

Resource:

| Resource ID | Symbol |
| --- | --- |
| `200` | `LED_RING_SERVICER_RESID` |

Commands:

| Command | Encoded value | Direction | Payload length | Response |
| --- | --- | --- | --- | --- |
| `LED_RING_SERVICER_CMD_WRITE_RAW` (`0`) | `0x00` | Write | `3 * LED_RING_NUM_LEDS` bytes | Status-only frame |
| `LED_RING_SERVICER_CMD_DOA_INDICATOR` (`1`) | `0x01` | Write | 4 bytes: enable, LED bytes 0..2 | Status-only frame |

For Satellite1, `LED_RING_NUM_LEDS` is `24`, so the raw write payload is
`72` bytes, three bytes per LED in the order the WS2812 LEDs expect.

`LED_RING_SERVICER_CMD_DOA_INDICATOR` enables (`1`) or disables (`0`) the
direction indicator. While enabled and the audio servicer reports a valid DOA,
the LED pointing at the talker shows the given three bytes (same byte order as
`WRITE_RAW`) on top of the last `WRITE_RAW` frame. The indicator follows the
DOA every 50 ms and disappears when the DOA is no longer valid. Nothing is
drawn until the first `WRITE_RAW` has been received, so sending
`DOA_INDICATOR` first does not blank the ring. Which LED faces
the North mic is set by `appconfLED_RING_DOA_LED_OFFSET` and
`appconfLED_RING_DOA_CLOCKWISE`.

The LED ring servicer does not implement read commands.

### Audio Servicer

References:

- `satellite-xmos-firmware/src/audio_servicer/audio_servicer.h`
- `satellite-xmos-firmware/src/audio_servicer/audio_cmds.h`
- `satellite-xmos-firmware/src/audio_servicer/audio_servicer.c`
- `satellite-xmos-firmware/src/audio/audio_ctrl.h`

Resource:

| Resource ID | Symbol |
| --- | --- |
| `230` | `AUDIO_SERVICER_RESID` |

Commands:

| Command | ID | Direction | Command-map payload length | SPI read request payload length |
| --- | --- | --- | --- | --- |
| `AUDIO_SERVICER_CMD_MIC_GAIN` | `0` | Read/write | 1 byte | 2 bytes |
| `AUDIO_SERVICER_CMD_MIC_MODE` | `1` | Read/write | 1 byte | 2 bytes |
| `AUDIO_SERVICER_CMD_DOA` | `2` | Read | 4 bytes | 5 bytes |
| `AUDIO_SERVICER_CMD_MIC_PAIR` | `3` | Read | 2 bytes | 3 bytes |
| `AUDIO_SERVICER_CMD_BEAM` | `4` | Read | 2 bytes | 3 bytes |
| `AUDIO_SERVICER_CMD_CH1_TAP` | `5` | Read/write | 1 byte | 2 bytes |
| `AUDIO_SERVICER_CMD_IC_FAST_HOLD` | `6` | Read/write | 1 byte | 2 bytes |
| `AUDIO_SERVICER_CMD_HPF` | `7` | Read/write | 1 byte | 2 bytes |
| `AUDIO_SERVICER_CMD_STEER_POLICY` | `8` | Read/write | 1 byte | 2 bytes |
| `AUDIO_SERVICER_CMD_WAKE_EVENT` | `9` | Read/write | 1 byte | 2 bytes |
| `AUDIO_SERVICER_CMD_REF_MIX` | `10` | Read/write | 1 byte | 2 bytes |
| `AUDIO_SERVICER_CMD_WAKE_TIMING` | `11` | Read | 8 bytes | 9 bytes |
| `AUDIO_SERVICER_CMD_CH1_AGC` | `12` | Read/write | 1 byte | 2 bytes |
| `AUDIO_SERVICER_CMD_AEC_MODE` | `13` | Read/write | 1 byte | 2 bytes |
| `AUDIO_SERVICER_CMD_SPEAKER_EQ` | `14` | Read/write | 60 bytes | 61 bytes |
| `AUDIO_SERVICER_CMD_SPEAKER_EQ_STATUS` | `15` | Read | 10 bytes | 11 bytes |
| `AUDIO_SERVICER_CMD_IC_DIR_HOLD` | `16` | Read/write | 1 byte | 2 bytes |

Read responses start with the command status byte, like the other servicers:
`[23, status, data...]` on the wire.

- `MIC_GAIN`: mic gain in dB, `0..30`, applied after the AEC. Default `20`.
  Larger values are rejected with `SERVICER_WRONG_PAYLOAD`.
- `MIC_MODE`: `0` East/West pair (default), `1` North/South pair,
  `2` average of (North, East) and (South, West), `3` automatic pair selection
  from the DOA, `4` DOA-steered beams (a beam at the talker, and a blocking
  beam as the IC noise reference). Other values are rejected with
  `SERVICER_WRONG_PAYLOAD`. Switching the pair or re-steering the beams makes
  the AEC and IC re-adapt briefly.
- `DOA`: azimuth in degrees as little-endian `uint16` (`0..359`, `0` = North
  mic, `90` = East mic), confidence (`0..255`), flags. Flag bit `0` is set
  while the result is valid (produced within the last ~0.5 s). Bit `1` is set
  when at least one new result was produced since the previous `DOA` read, so
  a host polling at any rate sees every update; the read clears it. The DOA
  only updates during speech. In `AEC_MODE` `0` it pauses while audio is played
  back and for ~400 ms after, so the speaker tail and room reverb do not steer
  it. In `AEC_MODE` `1` it runs on the echo cancelled mics and also updates during
  playback, in the frames where the talker is ~10 dB above the residual echo
  once the AEC has converged; it pauses for 60 ms after playback stops.
- `MIC_PAIR`: bitmask of the mics feeding pipeline channel 0, then channel 1.
  Bit `0` North, bit `1` South, bit `2` East, bit `3` West. Both are `0x0F` in
  beam mode.
- `BEAM`: beam steering azimuth in degrees as little-endian `uint16` (`0..359`,
  same convention as `DOA`), or `0xFFFF` when the mic mode is not `4`.
- `CH1_TAP`: what the right I2S channel (channel 1) carries. The left channel
  is always AEC+IC+NS+AGC. `0` AEC+IC+NS (default), `1` AEC+IC, before the NS,
  `2` AEC only (the beam or mic after the echo canceller). None of them has
  channel 0's AGC, so this is the channel to run a wake word engine on; see
  `CH1_AGC` for its own level control. Other values,
  and `1` or `2` in a build that skips the IC (or does not store its output,
  for `1`), are rejected with `SERVICER_WRONG_PAYLOAD`.
- `CH1_AGC`: `1` (default) levels channel 1 with an AGC of its own, made
  for a wake word engine that multiplies the channel by 4 (ESPHome's
  `micro_wake_word` `gain_factor: 4`): after that gain, speech peaks sit
  around -9..-3 dBFS and are soft clipped above -6 dBFS, never reaching full
  scale. It adapts on speech only, raising the gain by up to +18 dB over x4
  at +0.2 dB a frame and lowering it by up to -20 dB at -0.5 dB a frame. `0`
  gives the channel at the mic gain alone, as before (speech 5 dB above the
  usual level then clips in a x4). Writing `1` restarts the AGC from x4.
  Other values are rejected with `SERVICER_WRONG_PAYLOAD`.
- `IC_FAST_HOLD`: `1` (default) stops the interference canceller adapting
  within one or two frames of speech onset. `0` keeps the lib_voice timing,
  which adapts for the first ~350-450 ms of an utterance and so partly cancels
  the talker when the noise reference also hears them (mic pairs, or a beam
  pointing elsewhere). The filter leakage during speech keeps the lib_voice
  timing either way.
- `IC_DIR_HOLD`: `1` lets the interference canceller also adapt on speech from
  outside the beam, such as a TV, which it otherwise never does because a TV
  is speech too. Only has an effect in mic mode `4` with `STEER_POLICY` `1`,
  once a wake word was located. `0` (default) turns it off. Other values are
  rejected with `SERVICER_WRONG_PAYLOAD`.
- `HPF`: `1` (default) high-passes the four raw mics at 100 Hz before the
  mic front end and the AEC, `0` turns it off. Re-enabling
  clears the audio filter history. This setting controls the audio path; the DOA
  speech-energy/noise-floor detector always uses a separate 100 Hz high-pass copy
  of the four mics, with independent per-channel history. It does not add another
  filter to the audio path or alter the DOA playback gate.
- `STEER_POLICY`: what may move the beam (mic mode `4`) and the automatic
  pair (mode `3`). `0` any speech (default), `1` only wake words, `2` nothing.
  Under `0` and `1` a wake event steers at once. Other values are rejected with
  `SERVICER_WRONG_PAYLOAD`.
- `WAKE_EVENT`: write `1` right after a wake word was detected, `0` when the
  conversation it started has ended. On `1` the device locates the wake word
  from the DOA results of the ~0.75 s before the last ~300 ms (the time a
  detection takes to be reported) and, unless the policy is `2`,
  steers the beam (or picks the pair facing it) within a frame. Read `BEAM`
  ~50 ms later for the new steering. While a conversation is active, speech
  does not re-steer, for at most 60 s; another `1` (a new wake word) restarts
  that limit, with or without a `0` in between. Reads return `1` while the
  steering is held for a conversation: `0` after a `0` was written or once
  the 60 s ran out. Other values are rejected with `SERVICER_WRONG_PAYLOAD`.
- `REF_MIX`: what the AEC's mono speaker reference is mixed from. Must match
  what the speaker plays: `0` (L+R)/2 (default, the TAS2780 "Mono (Left +
  Right)" mode), `1` left, `2` right. A reference that does not match the
  speaker leaves most of the echo in the output (simulated: ~8 dB instead of
  ~28 dB echo reduction with the speaker on the left channel). Other values
  are rejected with `SERVICER_WRONG_PAYLOAD`.
- `AEC_MODE`: the channels the AEC cancels echo on. `0` (default): the mic
  front end first reduces the four mics to the two pipeline channels (pair,
  average or beam, see `MIC_MODE`), then the AEC runs on those two; what the
  `fixed_delay` build did up to v2.0.x. `1`: the AEC runs on all four mics
  and the mic front end on the echo cancelled mics, so switching pairs or
  re-steering the beam never disturbs the AEC, and the DOA keeps working
  during playback (see `DOA`); what the `aec4` build did. `1` costs more
  processing on the mic tile: simulated, the AEC stage takes ~10.0 ms of the
  15 ms frame instead of ~6.3 ms (see [voice-simulation.md](voice-simulation.md)),
  so check `STAGE_STATS_T1_AEC` in the stats servicer when using it. A switch resets the AEC, so for the first
  seconds after it the echo comes through until the filters converge again.
  Other values are rejected with `SERVICER_WRONG_PAYLOAD`.
- `SPEAKER_EQ`: equalizer and limiter on everything the speaker and line-out
  play, before the AEC reference. One write replaces the whole configuration;
  the change crossfades over 5 ms. Off (a bit exact pass-through) after boot,
  and whenever no filter has an effect and the preamp is 0 dB. Little endian:

  | Byte | Type | Field |
  | --- | --- | --- |
  | `0` | `uint8` | Version, `1` |
  | `1` | `int8` | Preamp in 0.5 dB steps, -24..+12 dB |
  | `2` | `uint8` | Limiter ceiling below full scale in 0.5 dB steps, 0..12 dB |
  | `3` | `uint8` | Reserved, `0` |
  | `4 + 7n` | | Filter `n`, 8 in total, applied in order |

  Each filter is `uint8` type (`0` none, `1` peak, `2` low shelf, `3` high
  shelf, `4` high-pass, `5` low-pass; the passes are 12 dB/oct), `uint16`
  frequency in Hz (20..20000), `int16` gain in 0.01 dB (-3000..1200, `0` for
  the passes) and `uint16` Q in 0.01 (10..1000). Values out of range, and
  filters that boost more than 18 dB together (a preamp below 0 dB counts), are
  rejected with `SERVICER_WRONG_PAYLOAD`; the previous configuration keeps
  playing. A read returns the last accepted configuration.
- `SPEAKER_EQ_STATUS`: byte `0` version `1`; byte `1` state: `0` off, `1`
  active, `2` overload (switched off after three frames in a row took over
  8 ms; the next `SPEAKER_EQ` write tries again); byte `2` result of the last
  write: `0` accepted, `1` invalid, `2` too much boost; byte `3` number of
  filters supported; then three `uint16`: deepest limiting since the previous
  read in 0.01 dB, processing time of the last 15 ms frame in us, and the
  longest since the previous read in us.

- `WAKE_TIMING`: how long the last wake word took to reach the device, to
  check that the wake word window leaves out the right amount of time.
  Filled within a frame of each `WAKE_EVENT` `1`, so read it ~30 ms later:

  | Byte | Value |
  | --- | --- |
  | `0` | Payload version, `1` |
  | `1` | Flags: bit 0 a wake word was handled since boot, bit 1 it was located |
  | `2..3` | Number of that wake word since boot (`uint16`, wraps); compare with the previous read to tell a new one |
  | `4..5` | Frames (15 ms) between the newest DOA result and the wake event (`uint16`), `0xFFFF` if there was none |
  | `6` | DOA results in the wake word window |
  | `7` | Frames the window leaves out before the wake event (`MIC_FRONTEND_WAKE_LATENCY_FRAMES`) |

  In a quiet room the newest DOA result is the end of the wake word, so
  bytes `4..5` are the time from the end of the wake word to the
  `WAKE_EVENT` write: the I2S path, the wake word engine and the SPI write.
  Room reverb makes it read a few frames short. Bytes `4..5` near `0` mean
  the engine fired before the wake word ended, or that other sound was
  located after it. Byte `7` should be at least the usual value of bytes
  `4..5`, or the window takes in what was said after the wake word.

Writes to `DOA`, `MIC_PAIR`, `BEAM` and `WAKE_TIMING` are rejected with `CONTROL_BAD_COMMAND`.

Settings are not persisted; they return to the defaults on reset.

### Stats Servicer

References:

- `satellite-xmos-firmware/src/stats_servicer/stats_servicer.h`
- `satellite-xmos-firmware/src/stats_servicer/stats_cmds.h`
- `satellite-xmos-firmware/src/stats_servicer/stats_servicer.c`
- `satellite-xmos-firmware/src/audio/stage_stats.h`

Resource:

| Resource ID | Symbol |
| --- | --- |
| `250` | `STATS_SERVICER_RESID` |

Diagnostics for checking the real-time headroom of the audio pipeline on
hardware. All commands are read only; values are little-endian.

| Command | ID | Direction | Command-map payload length | SPI read request payload length |
| --- | --- | --- | --- | --- |
| `STATS_SERVICER_CMD_STAGE_TIMES` | `0` | Read | 28 bytes | 29 bytes |
| `STATS_SERVICER_CMD_STACK_FREE` | `1` | Read | 14 bytes | 15 bytes |
| `STATS_SERVICER_CMD_HEAP_FREE` | `2` | Read | 16 bytes | 17 bytes |
| `STATS_SERVICER_CMD_AUDIO_QUALITY` | `3` | Read | 32 bytes | 33 bytes |

Stages, in the order every per-stage array uses:

| Index | Stage | Tile |
| --- | --- | --- |
| `0` | Mic front end and DOA | 1 |
| `1` | AEC and mic gain | 1 |
| `2` | Speaker reference 48 to 16 kHz | 1 |
| `3` | IC and VNR | 0 |
| `4` | NS | 0 |
| `5` | AGC | 0 |
| `6` | Pipeline output 16 to 48 kHz | 0 |

- `STAGE_TIMES`: 7 `uint16` with the last processing time of each stage in
  microseconds, then 7 `uint16` with the longest time since the previous
  `STAGE_TIMES` read; the read restarts the maxima. Times saturate at
  `65535`. A frame is 15 ms (15000 us); a stage taking longer cannot keep up.
  Stages 0, 1, 3, 4 and 5 run in separate tasks, so each has the full frame.
- `STACK_FREE`: 7 `uint16` with the lowest free stack seen in the task running
  each stage, in 4-byte words, sampled every 64 frames. `65535` until sampled.
  Stage 6 runs in the AGC task, so it reports the same task as stage 5.
- `HEAP_FREE`: 4 `uint32`: tile 0 free heap, tile 0 lowest free heap since
  boot, tile 1 free heap, tile 1 lowest free heap since boot, in bytes.

Writes are rejected with `CONTROL_BAD_COMMAND`.

#### Audio quality payload (version 1)

Read resource `250`, command `0x83`, request length `33` (the existing status
byte followed by exactly 32 data bytes). The following offsets exclude status.
All multibyte fields are little-endian. This command is additive: commands
`0`–`2`, their lengths, responses and reset-on-read behavior are unchanged.

| Data offset | Type | Meaning |
| --- | --- | --- |
| `0` | `uint8` | Payload version, `1` |
| `1` | `uint8` | Active AEC microphone channel count, `0`, `2` or `4` |
| `2` | `uint8` | Monitored output channel count: `2` with I2S output, otherwise `0` |
| `3` | `uint8` | Flags: bit 0 reference telemetry available; bit 1 at least one completed pipeline frame published; other bits zero |
| `4` | `uint32` | Completed pipeline frame sequence, modulo 2³² |
| `8` | `uint32` | Oldest reference frames actually removed from a full queue |
| `12` | `uint32` | New reference frames discarded because the retry enqueue failed |
| `16` | `int16[4]` | Smoothed ERLE per AEC microphone channel, in 0.01 dB; `-32768` means unavailable |
| `24` | `uint32[2]` | Samples at or above 0.99 full scale in magnitude, output channels left then right |

The payload always occupies 32 bytes, including unused ERLE slots. Hosts must
check version, channel counts and flags before interpreting measurements.
Before the first completed frame, bit 1 and the AEC count are zero, all ERLE
slots are unavailable, and all counters are zero. If processing stalls, the
last complete snapshot remains readable; an unchanged sequence can indicate
staleness. The sequence wraps and does not identify a firmware boot.

ERLE is `10 * log10(y_ema_energy[ch] / error_ema_energy[ch])`, using the lib_voice AEC's
existing time-domain energy estimates for the main filter, before downstream
mic gain, IC, NS and AGC. The pinned library uses an EMA retention factor of
0.98 per 240-sample/15 ms frame (about 0.74 s time constant); there is no second
telemetry smoother. Conversion to dB runs only in the stats reader, using the
mantissas and exponent difference to avoid floating-point energy underflow or
overflow. Values round to the nearest 0.01 dB (half away from zero) and clamp
to ±96.00 dB. Both energies zero, or either energy negative, yields unavailable.
Positive input with zero residual yields +96.00 dB; zero input with positive
residual yields -96.00 dB. This ratio is a diagnostic estimate, affected by
near-end speech and noise; it is not gated on far-end-only playback.

`AEC_MODE` `0` reports its two AEC input channels in current mic-front-end
order (pair/average/beam), while `AEC_MODE` `1` reports all four raw AEC
microphones in N, S, E, W order. `bypass`, or a build skipping the AEC, reports count zero
and four unavailable ERLE values. Skipping IC, NS or AGC does not disable AEC
telemetry or clipping counts. A build without I2S output reports output count
zero and zero clip counts. Reference availability reflects the configured
I2S reference path on the microphone tile; without it, bit 0 and drop counts
are zero. Unavailable and genuine zero values are distinguished by these
counts, flags and the ERLE sentinel.

Clipping counts inspect the final signed Q1.31 I2S output after output sample
rate conversion, including interpolation overshoot, independently on both
channels. With full scale defined as 2³¹, the inclusive integer test is
`sample >= 2126008812 || sample <= -2126008812`; `INT32_MIN` is counted safely.
Counts are samples, not clipped frames or peak amplitudes. At the supported
48 kHz output rate, a 15 ms frame contributes up to 720 per channel. Right
channel counts follow the selected output tap (or reference in bypass).

Reference counters increment at the existing nonblocking drop branch in
`speaker_pipeline_output()`. A failed initial enqueue alone does not count:
the consumer may have drained the queue before the attempted removal. The
oldest counter increments only on successful removal, and the newest counter
only on failed retry enqueue. Both may increment for one enqueue attempt.
Totals accompany the next successfully queued reference frame and then its
microphone frame through the AEC and tile-0 output. They therefore describe
the reference history attached to that output frame, rather than a live
cross-task read; reporting lags ongoing speaker drops while the pipeline is
stalled. The queue's drop-oldest policy is unchanged.

Both reference counters and both clip counters saturate at `UINT32_MAX`;
reads never clear them. All telemetry resets on firmware boot; there is no
runtime reset command. Hosts can take differences until saturation and must
handle reboot and sequence wrap. The existing stage-time command still resets
only its own maxima.

The final tile-0 output task assembles one snapshot from its frame's AEC
energies/reference totals and cumulative output clip counts. It tries a mutex
with zero timeout to publish a bounded copy; if a stats reader holds it, the
pipeline skips that publication and continues accumulating. The next successful
publication includes all intervening counts. The stats reader copies the last
complete snapshot under the same mutex and releases it before logarithms,
encoding or SPI work. Thus responses cannot mix fields from different
publications, and audio never waits for the telemetry reader. Reading telemetry
does not introduce a new intertile transaction: the bounded internal report
travels with the existing audio frame.

Host coverage is in `tests/test_audio_quality`, including wire bytes, energy
edge cases, clipping boundaries, saturating drop accounting, nonwaiting
publication under contention, and concurrent snapshot consistency. Target
builds, RAM/stack reports, frame-time overhead and physical audio quality must
be checked separately on an equipped XMOS environment; host results do not
measure those costs. No performance improvement is claimed.

### DFU Servicer

References:

- `satellite-xmos-firmware/src/dfu_int/dfu_servicer.h`
- `satellite-xmos-firmware/src/dfu_int/dfu_cmds.h`
- `satellite-xmos-firmware/src/dfu_int/dfu_cmds_map.h`
- `satellite-xmos-firmware/src/dfu_int/dfu_common.c`

Resource:

| Resource ID | Symbol |
| --- | --- |
| `240` | `DFU_CONTROLLER_SERVICER_RESID` |

Commands:

| Command | ID | Direction | Command-map payload length | SPI read request payload length |
| --- | --- | --- | --- | --- |
| `DFU_CONTROLLER_SERVICER_RESID_DFU_DETACH` | `0` | Write | 1 byte | N/A |
| `DFU_CONTROLLER_SERVICER_RESID_DFU_DNLOAD` | `1` | Write | 130 bytes | N/A |
| `DFU_CONTROLLER_SERVICER_RESID_DFU_UPLOAD` | `2` | Read | 130 bytes | 131 bytes |
| `DFU_CONTROLLER_SERVICER_RESID_DFU_GETSTATUS` | `3` | Read | 5 bytes | 6 bytes |
| `DFU_CONTROLLER_SERVICER_RESID_DFU_CLRSTATUS` | `4` | Write | 1 byte | N/A |
| `DFU_CONTROLLER_SERVICER_RESID_DFU_GETSTATE` | `5` | Read | 1 byte | 2 bytes |
| `DFU_CONTROLLER_SERVICER_RESID_DFU_ABORT` | `6` | Write | 1 byte | N/A |
| `DFU_CONTROLLER_SERVICER_RESID_DFU_SETALTERNATE` | `64` | Write | 1 byte | N/A |
| `DFU_CONTROLLER_SERVICER_RESID_DFU_TRANSFERBLOCK` | `65` | Read/write | 2 bytes | 3 bytes when read |
| `DFU_CONTROLLER_SERVICER_RESID_DFU_GETVERSION` | `88` | Read | 5 bytes | 6 bytes |
| `DFU_CONTROLLER_SERVICER_RESID_DFU_REBOOT` | `89` | Write | 1 byte | N/A |
| `DFU_CONTROLLER_SERVICER_RESID_DFU_GETFLASHSERIAL` | `90` | Read | 8 bytes | 9 bytes |
| `DFU_CONTROLLER_SERVICER_RESID_DFU_GETIMAGESTATUS` | `91` | Read | 1 byte | 2 bytes |
| `DFU_CONTROLLER_SERVICER_RESID_DFU_GETVARIANT` | `92` | Read | 1 byte | 2 bytes |

Read command encoded values set bit 7. For example,
`DFU_CONTROLLER_SERVICER_RESID_DFU_GETSTATUS` (`3`) is sent as `0x83` for a
read request.

The shared DFU servicer wrapper reserves byte `0` of read payloads for command
status. The SPI read request payload length is therefore one byte larger than
the DFU command-map payload length, and the wire response begins with
`CONTROL_RET_STATUS_PAYLOAD_AVAIL`.

The flash serial command reads the external SPI flash IC unique ID using command
`0x4B` with four dummy bytes. Its successful wire response is
`[23, CONTROL_SUCCESS, serial[0]..serial[7]]`.

The image status command returns one flag byte. Its successful wire response is
`[23, CONTROL_SUCCESS, flags]`.

Image status flags:

| Bit | Mask | Meaning |
| --- | --- | --- |
| `0` | `0x01` | Upgrade image present |
| `1` | `0x02` | Data partition available after the DFU image area |

The version command returns `[major, minor, patch, pre_release, counter]`,
where `pre_release` is `0` none, `1` alpha, `2` beta, `3` rc, `4` dev. Its
successful wire response is `[23, CONTROL_SUCCESS, major, minor, patch,
pre_release, counter]`.

The variant command returns one byte that identifies the firmware build
variant. Its successful wire response is `[23, CONTROL_SUCCESS, variant]`.

| Value | Variant | Release asset |
| --- | --- | --- |
| `0` | `fixed_delay` | `satellite1_xmos-<version>.factory.bin` |
| `1` | `bypass` | not released |
| `2` | `aec4` | `satellite1_xmos_aec4-<version>.factory.bin`, up to v2.0.2 |

Values are never renumbered; new variants get the next free value. Firmware
built before this command existed answers `CONTROL_BAD_COMMAND`; hosts should
treat that as `fixed_delay`, the only variant those releases shipped.

After v2.0.2 the `fixed_delay` build also covers `aec4`: it runs the AEC on
all four mics with `AUDIO_SERVICER_CMD_AEC_MODE` `1`, and no `aec4` image is
released. A host that wants `aec4` installs the `fixed_delay` image and
writes `AEC_MODE` `1`.

## Changelog

### Unreleased (protocol stays `0x11`)

- Added additive audio servicer command `AUDIO_SERVICER_CMD_WAKE_TIMING` (`11`).
- Added additive audio servicer command `AUDIO_SERVICER_CMD_CH1_AGC` (`12`),
  on by default: channel 1 (wake word) now has a level control of its own.
- The wake word is located from the ~0.75 s before the last ~300 ms instead
  of the last ~1.5 s, and the DOA removes steady noise (see `WAKE_EVENT`).
- Added additive audio servicer command `AUDIO_SERVICER_CMD_REF_MIX` (`10`).
  Both variants now cancel echo against one (mono) speaker reference.
- `aec4`: the DOA also updates during playback (see `DOA`).
- Added additive audio servicer command `AUDIO_SERVICER_CMD_AEC_MODE` (`13`).
  The `fixed_delay` build runs the AEC on the two front end channels (`0`,
  default) or on all four mics (`1`, what `aec4` did), switched at runtime;
  the `aec4` build and its release asset are gone. `HPF` now filters the raw
  mics in both modes.
- Added additive audio servicer commands `AUDIO_SERVICER_CMD_SPEAKER_EQ`
  (`14`) and `AUDIO_SERVICER_CMD_SPEAKER_EQ_STATUS` (`15`). Playback now has
  6 ms more latency, also with the equalizer off: 1 ms look-ahead for the
  limiter and a 5 ms reserve that covers the processing time. Hosts that sync
  playback should start it 6 ms earlier (Sendspin: `fixed_delay`).

### v2.0.0 (protocol stays `0x11`)

- Added `DFU_CONTROLLER_SERVICER_RESID_DFU_GETVARIANT` (`92`) to report the
  firmware variant. Additive only: existing commands and payloads are unchanged.

### `0x11`

- Added explicit SPI read-payload availability framing.
- Status-only frames after a write now carry the command's actual result.
  Previously byte `1` was always `CONTROL_SUCCESS` once the resource existed,
  even when the servicer rejected the value or the payload was truncated.
- Zero-length reads and payload lengths above 253 bytes are rejected with
  `CONTROL_DATA_LENGTH_ERROR` instead of reaching the servicers (a zero-length
  read of an off-tile resource used to halt the firmware on an assertion).
- A failed read never reports `CONTROL_SUCCESS` in its status byte, and the
  rest of a failed read payload is zero rather than stale buffer contents.
- `DFU_CONTROLLER_SERVICER_RESID_DFU_DNLOAD` rejects an embedded length above
  128 bytes with `SERVICER_WRONG_PAYLOAD` instead of halting on an assertion.
- Complete zero headers (`[00, 00, 00]`) are transport NOPs regardless of
  pending-read state. They do not dispatch special resource `0` or change the
  last-command status, and they stage a fresh successful status response after
  clocking the current response.
- Read responses now begin with `CONTROL_RET_STATUS_PAYLOAD_AVAIL` (`23`), followed by
  the payload prepared by the device-control read handler.
- Special resource reads now use the same status-plus-data payload convention as
  servicer reads: `[CONTROL_SUCCESS, value]`.
- One-byte read payloads are no longer collapsed into status-only responses.
- SPI seeds an initial status-only response after successful servicer
  registration so hosts can distinguish a live device from no response.
- Satellite1 reports device-control readiness in status-buffer index `0`, which
  moves GPIO status bytes one byte later on the SPI wire.
- Added additive DFU flash serial read command
  `DFU_CONTROLLER_SERVICER_RESID_DFU_GETFLASHSERIAL` (`90`).
- Added additive DFU image status read command
  `DFU_CONTROLLER_SERVICER_RESID_DFU_GETIMAGESTATUS` (`91`).
- Added the audio servicer (`230`): mic gain, mic mode, DOA and active mic
  pair. The device now waits for four servicers to register.
- Added mic mode `4` (DOA-steered beams) and the additive audio servicer read
  command `AUDIO_SERVICER_CMD_BEAM` (`4`).
- Added additive LED ring command `LED_RING_SERVICER_CMD_DOA_INDICATOR` (`1`).
- Added the stats servicer (`250`): audio stage processing times, stack and
  heap use. The device now waits for five servicers to register.
- Added additive audio servicer commands `AUDIO_SERVICER_CMD_CH1_TAP` (`5`),
  `AUDIO_SERVICER_CMD_IC_FAST_HOLD` (`6`), `AUDIO_SERVICER_CMD_HPF` (`7`),
  `AUDIO_SERVICER_CMD_STEER_POLICY` (`8`) and `AUDIO_SERVICER_CMD_WAKE_EVENT`
  (`9`).
- Added the additive audio servicer command `AUDIO_SERVICER_CMD_IC_DIR_HOLD`
  (`16`).

### `0x10`

- Previous baseline documented the existing SPI command framing and current
  Satellite1 servicer command set.
- Status-only responses used `tx[0] = 1`, `tx[1] = status`, and `tx[2..]` for
  the device status buffer.
- Servicer read response payloads were defined by individual servicer callbacks.
