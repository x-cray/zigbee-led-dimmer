/*
 * Battery Zigbee LED dimmer for the Seeed XIAO ESP32-C6
 *
 * Sleepy Zigbee end device exposing a dimmable light (On/Off + Level) and battery
 * voltage/percentage (Power Configuration). It switches the 6S pack to the 12 V BEC
 * with a high-side P-FET, PWM-dims the strip with a low-side N-FET, fades every change,
 * and latches a low-voltage cut-off.
 *
 * Fades: the Zigbee stack carries out every level change itself and reports it through
 * the set-attribute callback. For each command it first reports the level it already
 * has, then moves one step every 100 ms (a single step, at once, for a transition time
 * of 0). The dimmer follows those steps and smooths them. A MoveToLevel command is the
 * exception: a raw-frame hook reads its target and transition time, and the dimmer fades
 * there in one go. The stack's own path is not what the light should do then: when the
 * command also switches the light on, the stack starts from the level stored before,
 * not from dark.
 */
#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#ifdef CONFIG_PM_ENABLE
#include "esp_pm.h"
#endif

#include "esp_zigbee.h"
#include "ezbee/zha.h"

#include "battery.h"
#include "board.h"
#include "dimmer.h"

#define LIGHT_EP          10
#define MANUFACTURER_NAME "\x03" "DIY"
#define MODEL_IDENTIFIER  "\x0d" "zb-led-dimmer"
#define STORAGE_PARTITION "nvs"

/* Smoothing of the steps in which the stack moves the level */
#define STEP_FADE_MIN_MS 20
#define STEP_FADE_MAX_MS 200
#define STEP_DETECT_MS   300

/* A MoveToLevel command counts as in progress for its transition time plus this. The
 * stack's last step for it arrives when the transition time is up. */
#define MOVE_MARGIN_MS 2000

/* Waits between tries to get onto the network, joining or rejoining */
#define RETRY_MIN_MS  1000
#define RETRY_MAX_MS  (5 * 60 * 1000)
#define JOIN_RETRY_MS 5000 /* after a join attempt that was given up part-way */

#define PARENT_LOST_LOG_GAP_MS (60 * 1000) /* the signal comes with every poll that fails */

/* How long after the next poll was due the parent counts as answering again: see
 * parent_timer_cb(). A failed poll is reported some tens of milliseconds after it is sent. */
#define PARENT_ANSWER_MARGIN_MS 500

/* After a failed search or rejoin, list what is in range. Only when the next try is at least
 * this far away, so that the scan (about 2.3 s) is over before the next try starts. */
#define SCAN_LOG_MIN_GAP_MS 8000
#define SCAN_LOG_DELAY_MS   500
#define SCAN_LOG_DURATION   3 /* 138 ms a channel, the same as the search itself */

/* The library's RSSI for a neighbour it has not yet had a frame from. */
#define RSSI_NOT_MEASURED 127

static const char *TAG = "zb_dimmer";

/* Owned by the Zigbee task (raw handler and attribute callbacks run there), or
 * touched elsewhere only while holding the Zigbee lock. */
static struct {
    bool     active;  /* set by the command; counts while move_in_progress() says so */
    bool     started; /* the fade to the target has been handed to the dimmer */
    uint8_t  target;
    uint32_t fade_ms;
    int64_t  t_us;
} s_move; /* the last MoveToLevel command */
static int64_t       s_last_level_us;
static bool          s_on;
static uint8_t       s_level = 254;
static volatile bool s_joined;

static esp_timer_handle_t       s_commission_timer;
static ezb_bdb_comm_mode_mask_t s_commission_mode;
static uint32_t                 s_retry_ms = RETRY_MIN_MS;

/* ------------------------------------------------------------------------- */
/* Helpers                                                                    */
/* ------------------------------------------------------------------------- */

static uint32_t clamp_u32(uint32_t v, uint32_t lo, uint32_t hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static uint32_t max_u32(uint32_t a, uint32_t b)
{
    return a > b ? a : b;
}

static void apply_output(uint32_t fade_ms)
{
    const uint8_t level = s_on ? (s_level ? s_level : 1) : 0;
    dimmer_set_target(level, fade_ms);
}

/* Send an attribute report straight to the coordinator. Call from the Zigbee task or with the lock held. */
static void report_attr(uint16_t cluster_id, uint16_t attr_id)
{
    if (!s_joined) {
        return;
    }
    ezb_zcl_report_attr_cmd_t cmd = {
        .cmd_ctrl =
            {
                .dst_addr     = {.addr_mode = EZB_ADDR_MODE_SHORT, .u.short_addr = 0x0000},
                .dst_ep       = 1,
                .src_ep       = LIGHT_EP,
                .cluster_id   = cluster_id,
                .manuf_code   = EZB_ZCL_STD_MANUF_CODE,
                .fc.direction = EZB_ZCL_CMD_DIRECTION_TO_CLI,
            },
        .payload.attr_id = attr_id,
    };
    const ezb_err_t err = ezb_zcl_report_attr_cmd_req(&cmd);
    if (err != EZB_ERR_NONE) {
        ESP_LOGW(TAG, "Report 0x%04x/0x%04x failed (0x%04x)", cluster_id, attr_id, err);
    }
}

static void set_on_off_attr(bool on)
{
    uint8_t value = on ? 1 : 0;
    ezb_zcl_set_attr_value(LIGHT_EP, EZB_ZCL_CLUSTER_ID_ON_OFF, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_ON_OFF_ON_OFF_ID,
                           EZB_ZCL_STD_MANUF_CODE, &value, false);
}

/* Log how well the parent (the device this one talks through) is heard. The link quality is on
 * the same scale as the scan listing. Right after a join the library has only the link quality
 * of the parent's beacon, and RSSI_NOT_MEASURED as the RSSI; each frame the parent then sends
 * brings a real RSSI, and the link quality becomes that of the last few frames.
 * Runs in the Zigbee task. */
static void log_parent_link(void)
{
    ezb_nwk_info_iterator_t it = EZB_NWK_INFO_ITERATOR_INIT;
    ezb_nwk_neighbor_info_t nbr;
    for (int i = 0; i < 64 && ezb_nwk_get_next_neighbor(&it, &nbr) == EZB_ERR_NONE; i++) {
        if (nbr.relationship != EZB_NWK_RELATIONSHIP_PARENT) {
            continue;
        }
        if (nbr.rssi == RSSI_NOT_MEASURED) {
            ESP_LOGI(TAG, "Parent 0x%04hx: link quality %u from its beacon, RSSI not measured yet", nbr.short_addr,
                     nbr.lqi);
        } else {
            ESP_LOGI(TAG, "Parent 0x%04hx: RSSI %d dBm, link quality %u", nbr.short_addr, nbr.rssi, nbr.lqi);
        }
        return;
    }
    ESP_LOGW(TAG, "Parent not found in the neighbour table");
}

/* ------------------------------------------------------------------------- */
/* Level changes                                                              */
/* ------------------------------------------------------------------------- */

static bool move_in_progress(int64_t now_us)
{
    return s_move.active && (now_us - s_move.t_us) < ((int64_t)s_move.fade_ms + MOVE_MARGIN_MS) * 1000;
}

/* Hand the fade to the target of the MoveToLevel command to the dimmer. */
static uint32_t start_move_fade(void)
{
    const uint32_t fade_ms = max_u32(s_move.fade_ms, CONFIG_DIMMER_MIN_FADE_MS);
    s_move.started         = true;
    dimmer_set_target(s_move.target ? s_move.target : 1, fade_ms);
    return fade_ms;
}

/* Fade for one step of a level change that the stack makes on its own: as long as the
 * gap to the step before when steps come in a row, else the configured minimum. */
static uint32_t step_fade(int64_t now_us)
{
    const int64_t dt_ms = (now_us - s_last_level_us) / 1000;
    const bool    row   = s_last_level_us && dt_ms < STEP_DETECT_MS;
    s_last_level_us     = now_us;
    return row ? clamp_u32((uint32_t)dt_ms, STEP_FADE_MIN_MS, STEP_FADE_MAX_MS) : CONFIG_DIMMER_MIN_FADE_MS;
}

/* Look at Level Control commands before the stack handles them, to learn the target and
 * transition time of a MoveToLevel. Always returns false so the stack processes the frame. */
static bool zcl_raw_frame_handler(const ezb_zcl_raw_frame_t *frame)
{
    const ezb_zcl_cmd_hdr_t *hdr = frame ? frame->header : NULL;
    if (!hdr || hdr->dst_ep != LIGHT_EP || hdr->cluster_id != EZB_ZCL_CLUSTER_ID_LEVEL) {
        return false;
    }
    /* Only the cluster's own commands, sent to this light, from the standard command set. */
    if (EZB_ZCL_CMD_FC_GET_FRAME_TYPE(hdr->fc) != EZB_ZCL_FRAME_TYPE_CLUSTER_SPECIFIC ||
        EZB_ZCL_CMD_FC_IS_MANUF_SPEC(hdr->fc) || EZB_ZCL_CMD_FC_IS_TO_CLI_DIRECTION(hdr->fc)) {
        return false;
    }

    const int64_t  now = esp_timer_get_time();
    const uint8_t *p   = frame->payload;
    /* While the light is off, a MoveToLevel without On/Off leaves nothing to fade. */
    const bool move_to_level = hdr->cmd_id == EZB_ZCL_CMD_LEVEL_MOVE_TO_LEVEL_WITH_ON_OFF_ID ||
                               (hdr->cmd_id == EZB_ZCL_CMD_LEVEL_MOVE_TO_LEVEL_ID && s_on);
    if (!move_to_level || !p || frame->payload_length < 3) {
        /* Move, Step, Stop and the like: the stack moves the level in steps and the dimmer
         * follows them. A MoveToLevel still in progress ends here, at the level the stack
         * has reached. */
        if (move_in_progress(now) && s_move.started && s_on) {
            apply_output(CONFIG_DIMMER_MIN_FADE_MS);
        }
        s_move.active = false;
        return false;
    }

    const uint16_t transition = (uint16_t)(p[1] | (p[2] << 8));
    s_move.active             = true;
    s_move.started            = false;
    s_move.target             = p[0];
    s_move.fade_ms            = (transition == 0xFFFF) ? CONFIG_DIMMER_ON_FADE_MS : (uint32_t)transition * 100U;
    s_move.t_us               = now;
    ESP_LOGI(TAG, "Level command 0x%02x: target %u over %lu ms", hdr->cmd_id, s_move.target,
             (unsigned long)s_move.fade_ms);
    log_parent_link();
    return false;
}

/* ------------------------------------------------------------------------- */
/* ZCL callbacks                                                              */
/* ------------------------------------------------------------------------- */

static void handle_set_attr(const ezb_zcl_set_attr_value_message_t *msg)
{
    if (!msg || msg->info.dst_ep != LIGHT_EP || !msg->in.attribute.data.value) {
        return;
    }
    const ezb_zcl_attribute_t *attr = &msg->in.attribute;
    const int64_t              now  = esp_timer_get_time();

    if (msg->info.cluster_id == EZB_ZCL_CLUSTER_ID_ON_OFF && attr->id == EZB_ZCL_ATTR_ON_OFF_ON_OFF_ID) {
        s_on = *(const uint8_t *)attr->data.value != 0;
        uint32_t fade;
        if (s_on && move_in_progress(now) && !s_move.started) {
            fade = start_move_fade(); /* MoveToLevelWithOnOff from off: from dark to its target */
        } else {
            s_move.active = false;
            fade          = s_on ? CONFIG_DIMMER_ON_FADE_MS : CONFIG_DIMMER_OFF_FADE_MS;
            apply_output(fade);
        }
        ESP_LOGI(TAG, "On/Off -> %s (fade %lu ms)", s_on ? "on" : "off", (unsigned long)fade);
        log_parent_link();
    } else if (msg->info.cluster_id == EZB_ZCL_CLUSTER_ID_LEVEL && attr->id == EZB_ZCL_ATTR_LEVEL_CURRENT_LEVEL_ID) {
        const uint8_t level   = *(const uint8_t *)attr->data.value;
        const bool    changed = level != s_level;
        s_level               = level;
        if (move_in_progress(now)) {
            /* The first report after the command shows that the stack has taken it. From
             * then on the dimmer is on its own way to the target, and the stack's steps
             * towards it are only noted. */
            if (s_on && !s_move.started) {
                const uint32_t fade = start_move_fade();
                ESP_LOGI(TAG, "Level -> %u: fading to %u over %lu ms", level, s_move.target, (unsigned long)fade);
            } else {
                ESP_LOGI(TAG, "Level -> %u (MoveToLevel to %u in progress)", level, s_move.target);
            }
        } else if (changed) {
            const uint32_t fade = step_fade(now);
            ESP_LOGI(TAG, "Level -> %u (fade %lu ms)", level, (unsigned long)fade);
            if (s_on) {
                apply_output(fade);
            }
        } else {
            ESP_LOGI(TAG, "Level -> %u (no change)", level);
        }
    }
}

static void zcl_core_action_handler(ezb_zcl_core_action_callback_id_t callback_id, void *message)
{
    switch (callback_id) {
    case EZB_ZCL_CORE_SET_ATTR_VALUE_CB_ID:
        handle_set_attr((const ezb_zcl_set_attr_value_message_t *)message);
        break;
    default:
        ESP_LOGD(TAG, "ZCL core action 0x%04lx", (unsigned long)callback_id);
        break;
    }
}

/* ------------------------------------------------------------------------- */
/* Commissioning                                                              */
/* ------------------------------------------------------------------------- */

/* The wait before the next try to get onto the network. It doubles from one try to the
 * next, so that a network that stays away does not keep the radio searching, and starts
 * again from the minimum once the device is on a network. */
static uint32_t next_retry_ms(void)
{
    const uint32_t delay_ms = s_retry_ms;
    s_retry_ms              = delay_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : delay_ms * 2;
    return delay_ms;
}

/* Call from the Zigbee task or with the lock held. A new call replaces a pending one. */
static void schedule_commissioning(ezb_bdb_comm_mode_mask_t mode, uint32_t delay_ms)
{
    esp_timer_stop(s_commission_timer); /* fails when it is not running, which is fine */
    s_commission_mode = mode;
    esp_timer_start_once(s_commission_timer, (uint64_t)delay_ms * 1000);
}

static void commission_timer_cb(void *arg)
{
    esp_zigbee_lock_acquire(portMAX_DELAY);
    const ezb_err_t err = ezb_bdb_start_top_level_commissioning(s_commission_mode);
    if (err != EZB_ERR_NONE) {
        /* No signal will report on a try that did not start, so the next one is set here. */
        const uint32_t delay_ms = next_retry_ms();
        ESP_LOGW(TAG, "Commissioning did not start (0x%04x), next try in %lu s", (unsigned)err,
                 (unsigned long)(delay_ms / 1000));
        schedule_commissioning(s_commission_mode, delay_ms);
    }
    esp_zigbee_lock_release();
}

#if CONFIG_ZB_SCAN_LOG
static esp_timer_handle_t s_scan_timer;
static uint16_t           s_scan_heard;
static uint16_t           s_scan_open;

/* Runs in the Zigbee task: once for every beacon heard, then once with NULL at the end. */
static void scan_log_cb(ezb_nwk_active_scan_result_t *result, void *user_ctx)
{
    if (result) {
        s_scan_heard++;
        s_scan_open += result->permit_join ? 1 : 0;
        ESP_LOGI(TAG, "  PAN 0x%04x, channel %u, from 0x%04x: RSSI %d dBm, link quality %u, joining %s%s",
                 (unsigned)result->panid, (unsigned)result->channel_number, (unsigned)result->shortaddr,
                 (int)result->rssi, (unsigned)result->lqa, result->permit_join ? "open" : "closed",
                 result->enddev_capacity ? "" : ", no room for end devices");
        return;
    }
    if (s_scan_heard == 0) {
        ESP_LOGW(TAG, "Scan done: no Zigbee device heard on any channel");
    } else {
        ESP_LOGI(TAG, "Scan done: %u heard, %u with joining open (link quality needed to join: %u)",
                 (unsigned)s_scan_heard, (unsigned)s_scan_open, (unsigned)ezb_nwk_get_min_join_lqi());
    }
}

static void scan_timer_cb(void *arg)
{
    static const ezb_nwk_scan_req_t req = {
        .scan_type      = EZB_NWK_SCAN_TYPE_ACTIVE,
        .scan_duration  = SCAN_LOG_DURATION,
        .scan_channels  = CONFIG_ZB_CHANNEL_MASK,
        .active_scan_cb = scan_log_cb,
    };
    esp_zigbee_lock_acquire(portMAX_DELAY);
    if (!s_joined) {
        s_scan_heard = 0;
        s_scan_open  = 0;
        const ezb_err_t err = ezb_nwk_scan(&req);
        if (err == EZB_ERR_NONE) {
            ESP_LOGI(TAG, "Scanning for Zigbee devices in range");
        } else {
            ESP_LOGW(TAG, "Scan not started (0x%x)", (unsigned)err);
        }
    }
    esp_zigbee_lock_release();
}

/* Purely a log aid: it never starts or delays a join. */
static void scan_log_start(uint32_t next_try_ms)
{
    if (next_try_ms < SCAN_LOG_MIN_GAP_MS) {
        return;
    }
    if (!s_scan_timer) {
        const esp_timer_create_args_t args = {
            .callback = scan_timer_cb,
            .name     = "zb_scan",
        };
        if (esp_timer_create(&args, &s_scan_timer) != ESP_OK) {
            return;
        }
    }
    esp_timer_stop(s_scan_timer); /* fails when it is not running, which is fine */
    esp_timer_start_once(s_scan_timer, (uint64_t)SCAN_LOG_DELAY_MS * 1000);
}
#else
static inline void scan_log_start(uint32_t next_try_ms)
{
}
#endif

/* ------------------------------------------------------------------------- */
/* Parent watch                                                               */
/* ------------------------------------------------------------------------- */

static esp_timer_handle_t s_parent_timer;
static int64_t            s_parent_silent_us; /* first failure since the parent last answered; 0 while it answers */
static int64_t            s_parent_fail_us;   /* latest failure */
static uint32_t           s_parent_fails;

/*
 * The library reports every poll, and every frame, that the parent did not acknowledge, but
 * not the first one it acknowledges again. After a failed poll it polls again one keep-alive
 * interval later. So when that interval and a margin have passed without another failure,
 * the parent has answered.
 */
static void parent_timer_cb(void *arg)
{
    esp_zigbee_lock_acquire(portMAX_DELAY);
    if (s_parent_silent_us) {
        const int64_t due_us = s_parent_fail_us +
                               ((int64_t)ezb_nwk_get_keepalive_interval() + PARENT_ANSWER_MARGIN_MS) * 1000;
        const int64_t now_us = esp_timer_get_time();
        if (now_us < due_us) {
            /* Another failure came in while this waited for the lock, or the poll interval
             * has grown since the timer was set. */
            esp_timer_start_once(s_parent_timer, due_us - now_us);
        } else {
            if (s_joined) {
                /* first to last failure, rounded to a tenth of a second */
                const uint32_t tenths = (uint32_t)((s_parent_fail_us - s_parent_silent_us + 50000) / 100000);
                ESP_LOGI(TAG, "Parent answers again (failures: %lu, over %lu.%lu s)", (unsigned long)s_parent_fails,
                         (unsigned long)(tenths / 10), (unsigned long)(tenths % 10));
            }
            s_parent_silent_us = 0;
        }
    }
    esp_zigbee_lock_release();
}

/* Runs in the Zigbee task for every poll or frame that the parent did not acknowledge. */
static void parent_no_answer(void)
{
    const int64_t now_us = esp_timer_get_time();
    if (!s_parent_silent_us) {
        s_parent_silent_us = now_us;
        s_parent_fails     = 0;
        ESP_LOGW(TAG, "Parent does not answer");
    }
    s_parent_fails++;
    s_parent_fail_us = now_us;
    esp_timer_stop(s_parent_timer); /* fails when it is not running, which is fine */
    esp_timer_start_once(s_parent_timer,
                         ((uint64_t)ezb_nwk_get_keepalive_interval() + PARENT_ANSWER_MARGIN_MS) * 1000);
}

/* Runs in the Zigbee task once the device is on a network. */
static void on_joined(void)
{
    s_joined           = true;
    s_retry_ms         = RETRY_MIN_MS;
    s_parent_silent_us = 0;
    ezb_nwk_set_keepalive_interval(dimmer_is_powered() ? CONFIG_ZB_POLL_ON_MS : CONFIG_ZB_POLL_OFF_MS);

    /* The stack keeps the level across a reboot; pick it up from there. A level of 0 counts
     * too: switched on from there the stack reports no level, only "on", and the light then
     * comes on at its lowest brightness (see apply_output()), as the stack has it. */
    ezb_zcl_attr_desc_t level_desc = ezb_zcl_get_attr_desc(LIGHT_EP, EZB_ZCL_CLUSTER_ID_LEVEL, EZB_ZCL_CLUSTER_SERVER,
                                                           EZB_ZCL_ATTR_LEVEL_CURRENT_LEVEL_ID, EZB_ZCL_STD_MANUF_CODE);
    if (level_desc) {
        uint8_t level = 0;
        if (ezb_zcl_attr_desc_get_value(level_desc, &level) == EZB_ERR_NONE) {
            s_level = level;
        }
    }
    /* Tell the coordinator the state the light is really in, so that the UI matches: off
     * after a reboot, and as it was when the device left a network and has joined again. */
    set_on_off_attr(s_on);
    report_attr(EZB_ZCL_CLUSTER_ID_ON_OFF, EZB_ZCL_ATTR_ON_OFF_ON_OFF_ID);
    log_parent_link();
    ESP_LOGI(TAG, "On network: PAN 0x%04hx, channel %d, short 0x%04hx", ezb_nwk_get_panid(),
             ezb_nwk_get_current_channel(), ezb_nwk_get_short_address());
}

static bool zigbee_signal_handler(const ezb_app_signal_t *app_signal)
{
    const ezb_app_signal_type_t type = ezb_app_signal_get_type(app_signal);

    switch (type) {
    case EZB_ZDO_SIGNAL_SKIP_STARTUP:
        ESP_LOGI(TAG, "Initialising Zigbee stack");
        ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_INITIALIZATION);
        break;

    case EZB_BDB_SIGNAL_DEVICE_FIRST_START:
    case EZB_BDB_SIGNAL_DEVICE_REBOOT: {
        const ezb_bdb_comm_status_t status = *(const ezb_bdb_comm_status_t *)ezb_app_signal_get_params(app_signal);
        if (status == EZB_BDB_STATUS_SUCCESS) {
            /* Again here, in case starting the stack put the library's default (75) back. */
            ezb_nwk_set_min_join_lqi(CONFIG_ZB_MIN_JOIN_LQI);
            if (ezb_bdb_is_factory_new()) {
                ESP_LOGI(TAG, "Factory new: searching for a network to join (permit join in Z2M/ZHA)");
                ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_NETWORK_STEERING);
            } else {
                on_joined();
            }
        } else {
            const uint32_t delay_ms = next_retry_ms();
            ESP_LOGW(TAG, "%s failed (0x%02x), next try in %lu s", ezb_app_signal_to_string(type), status,
                     (unsigned long)(delay_ms / 1000));
            schedule_commissioning(EZB_BDB_MODE_INITIALIZATION, delay_ms);
            scan_log_start(delay_ms);
        }
    } break;

    case EZB_BDB_SIGNAL_STEERING: {
        const ezb_bdb_comm_status_t status = *(const ezb_bdb_comm_status_t *)ezb_app_signal_get_params(app_signal);
        if (status == EZB_BDB_STATUS_SUCCESS) {
            ESP_LOGI(TAG, "Joined network");
            on_joined();
        } else {
            const uint32_t delay_ms = next_retry_ms();
            ESP_LOGW(TAG, "No network to join (0x%02x), next try in %lu s", status, (unsigned long)(delay_ms / 1000));
            schedule_commissioning(EZB_BDB_MODE_NETWORK_STEERING, delay_ms);
            scan_log_start(delay_ms);
        }
    } break;

    case EZB_ZDO_SIGNAL_LEAVE: {
        const ezb_zdo_signal_leave_params_t *leave      = ezb_app_signal_get_params(app_signal);
        const bool                           was_joined = s_joined;
        s_joined                                        = false;
        if (leave && leave->leave_type == EZB_ZDO_LEAVE_TYPE_REJOIN) {
            /* The parent tells the device to come in again: it does that to a child it has
             * dropped from its table, after a long time out of reach, say. The library still
             * has the network's key and addresses, and initialisation rejoins with them, as
             * it does at boot. */
            ESP_LOGW(TAG, "Told to rejoin the network");
            schedule_commissioning(EZB_BDB_MODE_INITIALIZATION, RETRY_MIN_MS);
        } else {
            /* Also raised when a join attempt is given up part-way, before the device was let
             * in. That retry waits long enough for a scan log that has just started to finish. */
            ESP_LOGW(TAG, "%s", was_joined ? "Left the network; will look for one to join"
                                           : "Join attempt did not complete; will try again");
            schedule_commissioning(EZB_BDB_MODE_NETWORK_STEERING, was_joined ? 2000 : JOIN_RETRY_MS);
        }
    } break;

    case EZB_ZDO_SIGNAL_PARENT_LOST: {
        /* No poll has been answered for the whole end-device timeout (64 minutes), and the
         * signal comes again with every poll that fails from then on. The library keeps
         * polling the parent it had, so the link picks up again if that parent comes back.
         * It does not look for another parent, and while it counts itself as joined it
         * ignores a request to rejoin. A restart does it: at boot the device rejoins through
         * whatever is in range, with the growing waits of next_retry_ms(). A restart also
         * switches the strip off, so a light that is on is left alone.
         *
         * The library can rejoin without a restart (a leave with the rejoin flag, then
         * initialisation), but it erases the network data from flash at the leave and
         * writes it back only when the rejoin has succeeded. A reset in between, a flat
         * pack for one, would lose the pairing. */
        static int64_t next_log_us;
        parent_no_answer();
        if (!s_on && !dimmer_is_powered()) {
            ESP_LOGW(TAG, "Parent lost: restarting to rejoin the network");
            esp_restart();
        }
        const int64_t now = esp_timer_get_time();
        if (now >= next_log_us) {
            ESP_LOGW(TAG, "Parent lost while the light is on: still polling it, no restart");
            next_log_us = now + (int64_t)PARENT_LOST_LOG_GAP_MS * 1000;
        }
    } break;

    case EZB_NWK_SIGNAL_NETWORK_STATUS: {
        /* Until the end-device timeout is up, a poll or frame that the parent does not
         * acknowledge is reported here; after it, as EZB_ZDO_SIGNAL_PARENT_LOST. */
        const ezb_nwk_signal_network_status_params_t *status = ezb_app_signal_get_params(app_signal);
        if (status && status->status == EZB_NWK_NETWORK_STATUS_PARENT_LINK_FAILURE) {
            parent_no_answer();
        } else {
            ESP_LOGI(TAG, "Zigbee signal: %s (0x%02x), status 0x%02x", ezb_app_signal_to_string(type), type,
                     status ? status->status : 0xff);
        }
    } break;

    default:
        ESP_LOGI(TAG, "Zigbee signal: %s (0x%02x)", ezb_app_signal_to_string(type), type);
        break;
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* Device model                                                               */
/* ------------------------------------------------------------------------- */

static esp_err_t create_device(void)
{
    ezb_af_device_desc_t            dev_desc  = ezb_af_create_device_desc();
    ezb_zha_dimmable_light_config_t light_cfg = EZB_ZHA_DIMMABLE_LIGHT_CONFIG();
    light_cfg.basic_cfg.power_source          = EZB_ZCL_BASIC_POWER_SOURCE_BATTERY;
    light_cfg.on_off_cfg.on_off               = false;
    light_cfg.level_cfg.current_level         = 254;

    ezb_af_ep_desc_t ep_desc = ezb_zha_create_dimmable_light(LIGHT_EP, &light_cfg);

    ezb_zcl_cluster_desc_t basic = ezb_af_endpoint_get_cluster_desc(ep_desc, EZB_ZCL_CLUSTER_ID_BASIC, EZB_ZCL_CLUSTER_SERVER);
    ezb_zcl_basic_cluster_desc_add_attr(basic, EZB_ZCL_ATTR_BASIC_MANUFACTURER_NAME_ID, (void *)MANUFACTURER_NAME);
    ezb_zcl_basic_cluster_desc_add_attr(basic, EZB_ZCL_ATTR_BASIC_MODEL_IDENTIFIER_ID, (void *)MODEL_IDENTIFIER);

    /* Power Configuration: BatteryVoltage (0.1 V units) and BatteryPercentageRemaining (0.5 % units).
     * Z2M and ZHA show these as voltage and battery %. */
    ezb_zcl_power_config_cluster_server_config_t pc_cfg = {0};
    ezb_zcl_cluster_desc_t pc = ezb_zcl_power_config_create_cluster_desc(&pc_cfg, EZB_ZCL_CLUSTER_SERVER);
    uint8_t battery_voltage = 0, battery_percent = 0xFF;
    ezb_zcl_power_config_cluster_desc_add_attr(pc, EZB_ZCL_ATTR_POWER_CONFIG_BATTERY_VOLTAGE_ID, &battery_voltage);
    ezb_zcl_power_config_cluster_desc_add_attr(pc, EZB_ZCL_ATTR_POWER_CONFIG_BATTERY_PERCENTAGE_REMAINING_ID,
                                               &battery_percent);
    /* The library creates BatteryVoltage as read-only, as the ZCL specification has it, and
     * then refuses to report it (error 0x0005, not found). Mark it reportable, like the percentage. */
    ezb_zcl_attr_desc_t voltage_desc =
        ezb_zcl_cluster_get_attr_desc(pc, EZB_ZCL_ATTR_POWER_CONFIG_BATTERY_VOLTAGE_ID, EZB_ZCL_STD_MANUF_CODE);
    if (voltage_desc == EZB_INVALID_ZCL_ATTR_DESC ||
        ezb_zcl_attr_desc_set_access(voltage_desc, EZB_ZCL_ATTR_ACCESS_READ | EZB_ZCL_ATTR_ACCESS_REPORTING) !=
            EZB_ERR_NONE) {
        ESP_LOGW(TAG, "BatteryVoltage could not be made reportable; only the percentage will be reported");
    }
    ESP_RETURN_ON_FALSE(ezb_af_endpoint_add_cluster_desc(ep_desc, pc) == EZB_ERR_NONE, ESP_FAIL, TAG, "power cfg");

    ESP_RETURN_ON_FALSE(ezb_af_device_add_endpoint_desc(dev_desc, ep_desc) == EZB_ERR_NONE, ESP_FAIL, TAG, "endpoint");
    ESP_RETURN_ON_FALSE(ezb_af_device_desc_register(dev_desc) == EZB_ERR_NONE, ESP_FAIL, TAG, "register");

    ezb_zcl_core_action_handler_register(zcl_core_action_handler);
    ezb_zcl_raw_command_handler_register(zcl_raw_frame_handler);
    return ESP_OK;
}

static esp_err_t setup_commissioning(void)
{
    ezb_aps_secur_enable_distributed_security(false);
    ESP_RETURN_ON_FALSE(ezb_bdb_set_primary_channel_set(CONFIG_ZB_CHANNEL_MASK) == EZB_ERR_NONE, ESP_FAIL, TAG, "ch");
    ESP_RETURN_ON_FALSE(ezb_bdb_set_secondary_channel_set(CONFIG_ZB_CHANNEL_MASK) == EZB_ERR_NONE, ESP_FAIL, TAG, "ch2");
    ESP_RETURN_ON_FALSE(ezb_app_signal_add_handler(zigbee_signal_handler) == EZB_ERR_NONE, ESP_FAIL, TAG, "signals");
    const esp_timer_create_args_t timer = {
        .callback = commission_timer_cb,
        .name     = "zb_commission",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&timer, &s_commission_timer), TAG, "timer");
    const esp_timer_create_args_t parent_timer = {
        .callback = parent_timer_cb,
        .name     = "zb_parent",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&parent_timer, &s_parent_timer), TAG, "parent timer");
    ezb_nwk_set_rx_on_when_idle(false); /* sleepy end device: radio off between polls */
    ezb_nwk_set_min_join_lqi(CONFIG_ZB_MIN_JOIN_LQI);
    return ESP_OK;
}

static void zigbee_task(void *arg)
{
    esp_zigbee_config_t config = {
        .device_config =
            {
                .device_type         = EZB_NWK_DEVICE_TYPE_END_DEVICE,
                .install_code_policy = false,
                .zed_config =
                    {
                        .ed_timeout = EZB_NWK_ED_TIMEOUT_64MIN,
                        .keep_alive = CONFIG_ZB_POLL_OFF_MS,
                    },
            },
        .platform_config =
            {
                .storage_partition_name = STORAGE_PARTITION,
                .radio_config           = {.radio_mode = ESP_ZIGBEE_RADIO_MODE_NATIVE},
            },
    };

    ESP_ERROR_CHECK(esp_zigbee_init(&config));
    ESP_ERROR_CHECK(setup_commissioning());
    ESP_ERROR_CHECK(create_device());
    ESP_ERROR_CHECK(esp_zigbee_start(false));
    esp_zigbee_launch_mainloop();
    esp_zigbee_deinit();
    vTaskDelete(NULL);
}

/* ------------------------------------------------------------------------- */
/* Hooks from the dimmer and battery tasks                                    */
/* ------------------------------------------------------------------------- */

static void on_dimmer_power(bool powered)
{
    /* Poll fast while lit so dimming feels responsive; slow when off to save power. */
    if (!esp_zigbee_is_started()) {
        return;
    }
    if (esp_zigbee_lock_acquire(pdMS_TO_TICKS(500))) {
        ezb_nwk_set_keepalive_interval(powered ? CONFIG_ZB_POLL_ON_MS : CONFIG_ZB_POLL_OFF_MS);
        esp_zigbee_lock_release();
    }
}

static void on_battery_reading(const battery_reading_t *r)
{
    static int     last_voltage = -1;
    static int     last_percent = -1;
    static int64_t last_report_us;

    if (!esp_zigbee_is_started()) {
        return;
    }
    uint8_t voltage = (uint8_t)(r->pack_mv / 100 > 255 ? 255 : r->pack_mv / 100); /* 0.1 V */
    uint8_t percent = r->present ? (uint8_t)(r->percent * 2) : 0xFF;                /* 0.5 %, 0xFF = unknown */

    if (!esp_zigbee_lock_acquire(pdMS_TO_TICKS(1000))) {
        return;
    }
    ezb_zcl_set_attr_value(LIGHT_EP, EZB_ZCL_CLUSTER_ID_POWER_CONFIG, EZB_ZCL_CLUSTER_SERVER,
                           EZB_ZCL_ATTR_POWER_CONFIG_BATTERY_VOLTAGE_ID, EZB_ZCL_STD_MANUF_CODE, &voltage, false);
    ezb_zcl_set_attr_value(LIGHT_EP, EZB_ZCL_CLUSTER_ID_POWER_CONFIG, EZB_ZCL_CLUSTER_SERVER,
                           EZB_ZCL_ATTR_POWER_CONFIG_BATTERY_PERCENTAGE_REMAINING_ID, EZB_ZCL_STD_MANUF_CODE, &percent,
                           false);

    /* Report on a real change (0.2 V or 2 %) or at least every CONFIG_BATT_REPORT_MAX_S. */
    const int64_t now = esp_timer_get_time();
    const bool    due = last_voltage < 0 || abs((int)voltage - last_voltage) >= 2 ||
                     abs((int)percent - last_percent) >= 4 ||
                     (now - last_report_us) >= (int64_t)CONFIG_BATT_REPORT_MAX_S * 1000000;
    if (due && s_joined) {
        report_attr(EZB_ZCL_CLUSTER_ID_POWER_CONFIG, EZB_ZCL_ATTR_POWER_CONFIG_BATTERY_VOLTAGE_ID);
        report_attr(EZB_ZCL_CLUSTER_ID_POWER_CONFIG, EZB_ZCL_ATTR_POWER_CONFIG_BATTERY_PERCENTAGE_REMAINING_ID);
        last_voltage   = voltage;
        last_percent   = percent;
        last_report_us = now;
    }
    esp_zigbee_lock_release();
}

static void on_battery_cutoff(const battery_reading_t *r)
{
    ESP_LOGW(TAG, "Battery cut-off at %lu mV: switching off", (unsigned long)r->pack_mv);
    if (esp_zigbee_is_started() && esp_zigbee_lock_acquire(pdMS_TO_TICKS(2000))) {
        s_on = false;
        set_on_off_attr(false);
        uint8_t percent = 0;
        ezb_zcl_set_attr_value(LIGHT_EP, EZB_ZCL_CLUSTER_ID_POWER_CONFIG, EZB_ZCL_CLUSTER_SERVER,
                               EZB_ZCL_ATTR_POWER_CONFIG_BATTERY_PERCENTAGE_REMAINING_ID, EZB_ZCL_STD_MANUF_CODE,
                               &percent, false);
        report_attr(EZB_ZCL_CLUSTER_ID_ON_OFF, EZB_ZCL_ATTR_ON_OFF_ON_OFF_ID);
        report_attr(EZB_ZCL_CLUSTER_ID_POWER_CONFIG, EZB_ZCL_ATTR_POWER_CONFIG_BATTERY_PERCENTAGE_REMAINING_ID);
        esp_zigbee_lock_release();
    }
    dimmer_set_target(0, 2000); /* a visible slow fade-out says "battery empty" */
    dimmer_wait_off(5000);
    vTaskDelay(pdMS_TO_TICKS(1000)); /* let the reports go out */
}

/* ------------------------------------------------------------------------- */

void app_main(void)
{
    dimmer_gpio_safe(); /* BEC off before anything else */
    board_init();

    ESP_ERROR_CHECK(battery_init());
    battery_boot_check(); /* may go straight back to deep sleep */

    if (board_boot_button_held(CONFIG_ZB_FACTORY_RESET_WINDOW_MS, CONFIG_ZB_FACTORY_RESET_HOLD_MS)) {
        ESP_LOGW(TAG, "Factory reset: erasing Zigbee network data");
        ESP_ERROR_CHECK(nvs_flash_erase());
    }
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

#ifdef CONFIG_PM_ENABLE
    board_usb_guard_start(); /* before light sleep is switched on */
    const esp_pm_config_t pm = {
        .max_freq_mhz       = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .min_freq_mhz       = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .light_sleep_enable = true,
    };
    ESP_ERROR_CHECK(esp_pm_configure(&pm));
#endif

    ESP_ERROR_CHECK(dimmer_init(on_dimmer_power));
    xTaskCreate(zigbee_task, "Zigbee_main", 6144, NULL, 5, NULL);
    ESP_ERROR_CHECK(battery_start_monitor(on_battery_reading, on_battery_cutoff, dimmer_is_powered));
}
