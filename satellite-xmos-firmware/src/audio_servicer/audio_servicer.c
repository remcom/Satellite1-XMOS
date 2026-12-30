#include "debug_print.h"

#include <string.h>
#include <platform.h>
#include <xassert.h>

#include "platform/platform_conf.h"
#include "servicer.h"
#include "audio_servicer.h"
#include "audio_cmds.h"
#include "audio/audio_ctrl.h"
#include "audio/speaker_eq.h"

#include "FreeRTOS.h"

/* DOA update count at the previous DOA read; only the servicer task touches it */
static uint32_t doa_read_count;

/* speaker_eq_result_t of the last equalizer write, for hosts that don't read the write status */
static uint8_t speaker_eq_result;

static control_cmd_info_t audio_servicer_resid_cmd_map[] = {
    { AUDIO_SERVICER_CMD_MIC_GAIN,     1, sizeof(uint8_t), CMD_READ_WRITE },
    { AUDIO_SERVICER_CMD_MIC_MODE,     1, sizeof(uint8_t), CMD_READ_WRITE },
    { AUDIO_SERVICER_CMD_DOA,          4, sizeof(uint8_t), CMD_READ_ONLY  },
    { AUDIO_SERVICER_CMD_MIC_PAIR,     2, sizeof(uint8_t), CMD_READ_ONLY  },
    { AUDIO_SERVICER_CMD_BEAM,         2, sizeof(uint8_t), CMD_READ_ONLY  },
    { AUDIO_SERVICER_CMD_CH1_TAP,      1, sizeof(uint8_t), CMD_READ_WRITE },
    { AUDIO_SERVICER_CMD_IC_FAST_HOLD, 1, sizeof(uint8_t), CMD_READ_WRITE },
    { AUDIO_SERVICER_CMD_HPF,          1, sizeof(uint8_t), CMD_READ_WRITE },
    { AUDIO_SERVICER_CMD_STEER_POLICY, 1, sizeof(uint8_t), CMD_READ_WRITE },
    { AUDIO_SERVICER_CMD_WAKE_EVENT,   1, sizeof(uint8_t), CMD_READ_WRITE },
    { AUDIO_SERVICER_CMD_REF_MIX,      1, sizeof(uint8_t), CMD_READ_WRITE },
    { AUDIO_SERVICER_CMD_WAKE_TIMING,  AUDIO_SERVICER_WAKE_TIMING_BYTES, sizeof(uint8_t), CMD_READ_ONLY },
    { AUDIO_SERVICER_CMD_CH1_AGC,      1, sizeof(uint8_t), CMD_READ_WRITE },
    { AUDIO_SERVICER_CMD_AEC_MODE,     1, sizeof(uint8_t), CMD_READ_WRITE },
    { AUDIO_SERVICER_CMD_SPEAKER_EQ,   SPEAKER_EQ_CONFIG_BYTES, sizeof(uint8_t), CMD_READ_WRITE },
    { AUDIO_SERVICER_CMD_SPEAKER_EQ_STATUS, AUDIO_SERVICER_SPEAKER_EQ_STATUS_BYTES, sizeof(uint8_t), CMD_READ_ONLY },
    { AUDIO_SERVICER_CMD_IC_DIR_HOLD,  1, sizeof(uint8_t), CMD_READ_WRITE },
};

//-----------------Servicer read write callback functions-----------------------//
DEVICE_CONTROL_CALLBACK_ATTR
static control_ret_t audio_servicer_read_cmd(control_resid_t resid, control_cmd_t cmd, uint8_t *payload, size_t payload_len, void *app_data)
{
    servicer_t *servicer = (servicer_t*)app_data;

    // For read commands, payload[0] is reserved for status. So payload_len is one more than the payload_len stored in the resource command map
    payload_len -= 1;
    uint8_t *payload_ptr = &payload[1];

    control_resource_info_t *current_res_info = get_res_info(resid, servicer);
    xassert(current_res_info != NULL);
    control_cmd_info_t *current_cmd_info;
    control_ret_t ret = validate_cmd(&current_cmd_info, current_res_info, cmd, payload_ptr, payload_len);
    if(ret != CONTROL_SUCCESS)
    {
        payload[0] = ret;
        return ret;
    }

    switch (CONTROL_CMD_CLEAR_READ(cmd))
    {
    case AUDIO_SERVICER_CMD_MIC_GAIN:
        payload_ptr[0] = (uint8_t) audio_ctrl_get_mic_gain_db();
        break;

    case AUDIO_SERVICER_CMD_MIC_MODE:
        payload_ptr[0] = (uint8_t) audio_ctrl_get_mic_mode();
        break;

    case AUDIO_SERVICER_CMD_DOA:
    {
        const uint32_t count = audio_ctrl_get_doa_update_count();
        const doa_result_t doa = audio_ctrl_get_doa();
        const int updated = count != doa_read_count;
        doa_read_count = count;
        payload_ptr[0] = (uint8_t)(doa.azimuth_deg & 0xFF);
        payload_ptr[1] = (uint8_t)(doa.azimuth_deg >> 8);
        payload_ptr[2] = doa.confidence;
        payload_ptr[3] = (doa.valid ? AUDIO_SERVICER_DOA_FLAG_VALID : 0) |
                         (updated ? AUDIO_SERVICER_DOA_FLAG_UPDATED : 0);
        break;
    }

    case AUDIO_SERVICER_CMD_MIC_PAIR:
        audio_ctrl_get_mic_masks(&payload_ptr[0], &payload_ptr[1]);
        break;

    case AUDIO_SERVICER_CMD_BEAM:
    {
        const uint16_t azimuth = audio_ctrl_get_beam_azimuth();
        payload_ptr[0] = (uint8_t)(azimuth & 0xFF);
        payload_ptr[1] = (uint8_t)(azimuth >> 8);
        break;
    }

    case AUDIO_SERVICER_CMD_CH1_TAP:
        payload_ptr[0] = (uint8_t) audio_ctrl_get_ch1_tap();
        break;

    case AUDIO_SERVICER_CMD_IC_FAST_HOLD:
        payload_ptr[0] = (uint8_t) audio_ctrl_get_ic_fast_hold();
        break;

    case AUDIO_SERVICER_CMD_IC_DIR_HOLD:
        payload_ptr[0] = (uint8_t) audio_ctrl_get_ic_dir_hold();
        break;

    case AUDIO_SERVICER_CMD_HPF:
        payload_ptr[0] = (uint8_t) audio_ctrl_get_hpf();
        break;

    case AUDIO_SERVICER_CMD_STEER_POLICY:
        payload_ptr[0] = (uint8_t) audio_ctrl_get_steer_policy();
        break;

    case AUDIO_SERVICER_CMD_WAKE_EVENT:
        payload_ptr[0] = (uint8_t) audio_ctrl_get_conversation_held();
        break;

    case AUDIO_SERVICER_CMD_REF_MIX:
        payload_ptr[0] = (uint8_t) audio_ctrl_get_ref_mix();
        break;

    case AUDIO_SERVICER_CMD_CH1_AGC:
        payload_ptr[0] = (uint8_t) audio_ctrl_get_ch1_agc();
        break;

    case AUDIO_SERVICER_CMD_AEC_MODE:
        payload_ptr[0] = (uint8_t) audio_ctrl_get_aec_mode();
        break;

    case AUDIO_SERVICER_CMD_SPEAKER_EQ:
        speaker_eq_get_config(payload_ptr);
        break;

    case AUDIO_SERVICER_CMD_SPEAKER_EQ_STATUS:
    {
        speaker_eq_status_t status;
        speaker_eq_read_status(&status);
        payload_ptr[0] = AUDIO_SERVICER_SPEAKER_EQ_STATUS_VERSION;
        payload_ptr[1] = (uint8_t) status.state;
        payload_ptr[2] = speaker_eq_result;
        payload_ptr[3] = SPEAKER_EQ_MAX_FILTERS;
        payload_ptr[4] = (uint8_t)(status.limiter_cdb & 0xFF);
        payload_ptr[5] = (uint8_t)(status.limiter_cdb >> 8);
        payload_ptr[6] = (uint8_t)(status.time_us & 0xFF);
        payload_ptr[7] = (uint8_t)(status.time_us >> 8);
        payload_ptr[8] = (uint8_t)(status.max_time_us & 0xFF);
        payload_ptr[9] = (uint8_t)(status.max_time_us >> 8);
        break;
    }

    case AUDIO_SERVICER_CMD_WAKE_TIMING:
    {
        uint16_t wake_count;
        uint16_t newest_age;
        uint8_t window_results;
        int located;
        const int handled = audio_ctrl_get_wake_timing(&wake_count, &newest_age, &window_results, &located);
        payload_ptr[0] = AUDIO_SERVICER_WAKE_TIMING_VERSION;
        payload_ptr[1] = (handled ? AUDIO_SERVICER_WAKE_TIMING_FLAG_HANDLED : 0) |
                         (handled && located ? AUDIO_SERVICER_WAKE_TIMING_FLAG_LOCATED : 0);
        payload_ptr[2] = (uint8_t)(wake_count & 0xFF);
        payload_ptr[3] = (uint8_t)(wake_count >> 8);
        payload_ptr[4] = (uint8_t)(newest_age & 0xFF);
        payload_ptr[5] = (uint8_t)(newest_age >> 8);
        payload_ptr[6] = window_results;
        payload_ptr[7] = MIC_FRONTEND_WAKE_LATENCY_FRAMES;
        break;
    }

    default:
        ret = CONTROL_BAD_COMMAND;
        break;
    }

    payload[0] = ret;
    return ret;
}

DEVICE_CONTROL_CALLBACK_ATTR
static control_ret_t audio_servicer_write_cmd(control_resid_t resid, control_cmd_t cmd, const uint8_t *payload, size_t payload_len, void *app_data)
{
    servicer_t *servicer = (servicer_t*)app_data;

    control_resource_info_t *current_res_info = get_res_info(resid, servicer);
    xassert(current_res_info != NULL);
    control_cmd_info_t *current_cmd_info;
    control_ret_t ret = validate_cmd(&current_cmd_info, current_res_info, cmd, payload, payload_len);
    if(ret != CONTROL_SUCCESS)
    {
        return ret;
    }
    if(current_cmd_info->cmd_rw_type == CMD_READ_ONLY)
    {
        return CONTROL_BAD_COMMAND;
    }

    switch (CONTROL_CMD_CLEAR_READ(cmd))
    {
    case AUDIO_SERVICER_CMD_MIC_GAIN:
        if (audio_ctrl_set_mic_gain_db(payload[0]) != 0) {
            ret = SERVICER_WRONG_PAYLOAD;
        }
        break;

    case AUDIO_SERVICER_CMD_MIC_MODE:
        if (audio_ctrl_set_mic_mode(payload[0]) != 0) {
            ret = SERVICER_WRONG_PAYLOAD;
        }
        break;

    case AUDIO_SERVICER_CMD_CH1_TAP:
        if (audio_ctrl_set_ch1_tap(payload[0]) != 0) {
            ret = SERVICER_WRONG_PAYLOAD;
        }
        break;

    case AUDIO_SERVICER_CMD_IC_FAST_HOLD:
        if (payload[0] > 1) {
            ret = SERVICER_WRONG_PAYLOAD;
        } else {
            audio_ctrl_set_ic_fast_hold(payload[0]);
        }
        break;

    case AUDIO_SERVICER_CMD_IC_DIR_HOLD:
        if (payload[0] > 1) {
            ret = SERVICER_WRONG_PAYLOAD;
        } else {
            audio_ctrl_set_ic_dir_hold(payload[0]);
        }
        break;

    case AUDIO_SERVICER_CMD_CH1_AGC:
        if (payload[0] > 1) {
            ret = SERVICER_WRONG_PAYLOAD;
        } else {
            audio_ctrl_set_ch1_agc(payload[0]);
        }
        break;

    case AUDIO_SERVICER_CMD_HPF:
        if (payload[0] > 1) {
            ret = SERVICER_WRONG_PAYLOAD;
        } else {
            audio_ctrl_set_hpf(payload[0]);
        }
        break;

    case AUDIO_SERVICER_CMD_STEER_POLICY:
        if (audio_ctrl_set_steer_policy(payload[0]) != 0) {
            ret = SERVICER_WRONG_PAYLOAD;
        }
        break;

    case AUDIO_SERVICER_CMD_WAKE_EVENT:
        if (payload[0] > 1) {
            ret = SERVICER_WRONG_PAYLOAD;
        } else {
            audio_ctrl_wake_event(payload[0]);
        }
        break;

    case AUDIO_SERVICER_CMD_REF_MIX:
        if (audio_ctrl_set_ref_mix(payload[0]) != 0) {
            ret = SERVICER_WRONG_PAYLOAD;
        }
        break;

    case AUDIO_SERVICER_CMD_AEC_MODE:
        if (audio_ctrl_set_aec_mode(payload[0]) != 0) {
            ret = SERVICER_WRONG_PAYLOAD;
        }
        break;

    case AUDIO_SERVICER_CMD_SPEAKER_EQ:
        speaker_eq_result = (uint8_t) speaker_eq_set_config(payload);
        if (speaker_eq_result != SPEAKER_EQ_OK) {
            ret = SERVICER_WRONG_PAYLOAD;
        }
        break;

    default:
        ret = CONTROL_BAD_COMMAND;
        break;
    }

    return ret;
}


void audio_servicer_init(servicer_t *servicer)
{
    static control_resource_info_t audio_res_info[NUM_RESOURCES_AUDIO_SERVICER];

    memset(servicer, 0, sizeof(servicer_t));
    servicer->id = AUDIO_SERVICER_RESID;
    servicer->start_io = 0;
    servicer->num_resources = NUM_RESOURCES_AUDIO_SERVICER;

    servicer->res_info = &audio_res_info[0];
    servicer->res_info[0].resource = AUDIO_SERVICER_RESID;
    servicer->res_info[0].command_map.num_commands = NUM_AUDIO_SERVICER_CMDS;
    servicer->res_info[0].command_map.commands = audio_servicer_resid_cmd_map;
}

void audio_servicer(void *args)
{
    device_control_servicer_t servicer_ctx;

    servicer_register_ctx_t *servicer_reg_ctx = (servicer_register_ctx_t*)args;
    servicer_t *servicer = servicer_reg_ctx->servicer;
    xassert(servicer != NULL);

    control_resid_t resources[NUM_RESOURCES_AUDIO_SERVICER];
    for(int i=0; i<servicer->num_resources; i++)
    {
        resources[i] = servicer->res_info[i].resource;
    }

    control_ret_t dc_ret = device_control_servicer_register(&servicer_ctx,
                                                            servicer_reg_ctx->device_control_ctx,
                                                            servicer_reg_ctx->device_control_ctx_count,
                                                            resources, servicer->num_resources);
    xassert(dc_ret == CONTROL_SUCCESS);

    for(;;){
        device_control_servicer_cmd_recv(&servicer_ctx, audio_servicer_read_cmd, audio_servicer_write_cmd, servicer, RTOS_OSAL_WAIT_FOREVER);
    }
}
