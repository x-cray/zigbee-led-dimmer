/*
 * Battery Zigbee LED dimmer for the Seeed XIAO ESP32-C6 or an ESP32-H2 SuperMini
 *
 * Sleepy Zigbee end device exposing a dimmable light (On/Off + Level) and battery
 * voltage/percentage (Power Configuration). It switches the 6S pack to the 12 V BEC
 * with a high-side P-FET, PWM-dims the strip with a low-side N-FET, fades every change,
 * and latches a low-voltage cut-off.
 *
 * Fades: the Zigbee stack ramps CurrentLevel itself during a transition and reports
 * each step through the set-attribute callback. A raw-frame hook reads the requested
 * transition time first, so the dimmer can either follow the stack's steps smoothly
 * or, if the stack jumps straight to the target, fade over the requested time itself.
 */
#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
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

/* ZCL frame control */
#define ZCL_FC_FRAME_TYPE_MASK     0x03
#define ZCL_FC_CLUSTER_SPECIFIC    0x01
#define ZCL_FC_DIRECTION_TO_CLIENT 0x08

/* Level Control commands */
#define LVL_CMD_MOVE_TO_LEVEL         0x00
#define LVL_CMD_STEP                  0x02
#define LVL_CMD_MOVE_TO_LEVEL_WITH_OO 0x04
#define LVL_CMD_STEP_WITH_OO          0x06

/* Smoothing when the stack ramps the level in steps */
#define STEP_FADE_MIN_MS 20
#define STEP_FADE_MAX_MS 200
#define STEP_DETECT_MS   300

#define STEER_RETRY_MIN_MS 1000
#define STEER_RETRY_MAX_MS (5 * 60 * 1000)
#define JOIN_RETRY_MS      5000 /* after a join attempt that was given up part-way */

/* After a failed search, list what is in range. Only when the next try is at least this
 * far away, so that the scan (about 2.3 s) is over before the search starts again. */
#define SCAN_LOG_MIN_GAP_MS 8000
#define SCAN_LOG_DELAY_MS   500
#define SCAN_LOG_DURATION   3 /* 138 ms a channel, the same as the search itself */

/* The library's RSSI for a neighbour it has not yet had a frame from. */
#define RSSI_NOT_MEASURED 127

static const char *TAG = "zb_dimmer";

/* Owned by the Zigbee task (raw handler and attribute callbacks run there), or
 * touched elsewhere only while holding the Zigbee lock. */
static struct {
    bool     valid;
    bool     stepping;
    uint8_t  target;
    uint32_t fade_ms;
    int64_t  t_us;
} s_pending;
static int64_t       s_last_level_us;
static bool          s_on;
static uint8_t       s_level = 254;
static volatile bool s_joined;

static esp_timer_handle_t s_commission_timer;
static uint32_t           s_steer_retry_ms = STEER_RETRY_MIN_MS;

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
/* Transition tracking                                                        */
/* ------------------------------------------------------------------------- */

/* Peek at Level Control commands before the stack handles them, to learn the
 * requested transition time. Always returns false so the stack processes the frame. */
static bool zcl_raw_frame_handler(const ezb_zcl_raw_frame_t *frame)
{
    const ezb_zcl_cmd_hdr_t *hdr = frame ? frame->header : NULL;
    if (!hdr || hdr->dst_ep != LIGHT_EP || hdr->cluster_id != EZB_ZCL_CLUSTER_ID_LEVEL) {
        return false;
    }
    if ((hdr->fc & ZCL_FC_FRAME_TYPE_MASK) != ZCL_FC_CLUSTER_SPECIFIC || (hdr->fc & ZCL_FC_DIRECTION_TO_CLIENT)) {
        return false;
    }

    const uint8_t *p   = frame->payload;
    const uint16_t len = frame->payload_length;
    uint8_t        target;
    uint16_t       transition;

    switch (hdr->cmd_id) {
    case LVL_CMD_MOVE_TO_LEVEL:
    case LVL_CMD_MOVE_TO_LEVEL_WITH_OO:
        if (!p || len < 3) {
            return false;
        }
        target     = p[0];
        transition = (uint16_t)(p[1] | (p[2] << 8));
        break;
    case LVL_CMD_STEP:
    case LVL_CMD_STEP_WITH_OO: {
        if (!p || len < 4) {
            return false;
        }
        int t      = (int)s_level + (p[0] == 0 ? (int)p[1] : -(int)p[1]);
        target     = (uint8_t)(t < 1 ? 1 : (t > 254 ? 254 : t));
        transition = (uint16_t)(p[2] | (p[3] << 8));
    } break;
    default:
        /* Move / Stop: the stack ramps CurrentLevel at a rate; each step gets smoothed. */
        s_pending.valid = false;
        return false;
    }

    s_pending.valid    = true;
    s_pending.stepping = false;
    s_pending.target   = target;
    s_pending.fade_ms  = (transition == 0xFFFF) ? CONFIG_DIMMER_ON_FADE_MS : (uint32_t)transition * 100U;
    s_pending.t_us     = esp_timer_get_time();
    ESP_LOGI(TAG, "Level command 0x%02x: target %u over %lu ms", hdr->cmd_id, target,
             (unsigned long)s_pending.fade_ms);
    log_parent_link();
    return false;
}

static bool pending_is_live(int64_t now_us)
{
    return s_pending.valid && (now_us - s_pending.t_us) < ((int64_t)s_pending.fade_ms + 2000) * 1000;
}

static uint32_t fade_for_level_update(uint8_t level, int64_t now_us)
{
    const uint32_t dt_ms = s_last_level_us ? (uint32_t)((now_us - s_last_level_us) / 1000) : UINT32_MAX;
    s_last_level_us      = now_us;

    if (pending_is_live(now_us)) {
        if (level == s_pending.target) {
            /* Either the stack jumped straight to the target (fade over the requested
             * time ourselves) or this is the last of its steps. */
            const uint32_t fade = s_pending.stepping ? clamp_u32(dt_ms, STEP_FADE_MIN_MS, STEP_FADE_MAX_MS)
                                                     : max_u32(s_pending.fade_ms, CONFIG_DIMMER_MIN_FADE_MS);
            s_pending.valid = false;
            return fade;
        }
        s_pending.stepping = true; /* the stack is ramping the level itself */
        return clamp_u32(dt_ms, STEP_FADE_MIN_MS, STEP_FADE_MAX_MS);
    }

    s_pending.valid = false;
    if (dt_ms < STEP_DETECT_MS) {
        return clamp_u32(dt_ms, STEP_FADE_MIN_MS, STEP_FADE_MAX_MS); /* Move command ramp */
    }
    return CONFIG_DIMMER_MIN_FADE_MS;
}

static uint32_t fade_for_on_off(bool on, int64_t now_us)
{
    if (pending_is_live(now_us) && !s_pending.stepping && (now_us - s_pending.t_us) < 300000) {
        return max_u32(s_pending.fade_ms, CONFIG_DIMMER_MIN_FADE_MS); /* MoveToLevelWithOnOff */
    }
    return on ? CONFIG_DIMMER_ON_FADE_MS : CONFIG_DIMMER_OFF_FADE_MS;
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
        s_on                = *(const uint8_t *)attr->data.value != 0;
        const uint32_t fade = fade_for_on_off(s_on, now);
        ESP_LOGI(TAG, "On/Off -> %s (fade %lu ms)", s_on ? "on" : "off", (unsigned long)fade);
        log_parent_link();
        apply_output(fade);
    } else if (msg->info.cluster_id == EZB_ZCL_CLUSTER_ID_LEVEL && attr->id == EZB_ZCL_ATTR_LEVEL_CURRENT_LEVEL_ID) {
        const uint8_t  level = *(const uint8_t *)attr->data.value;
        const uint32_t fade  = fade_for_level_update(level, now);
        s_level              = level;
        ESP_LOGD(TAG, "Level -> %u (fade %lu ms)", level, (unsigned long)fade);
        if (s_on) {
            apply_output(fade);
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

static void commission_timer_cb(void *arg)
{
    const ezb_bdb_comm_mode_mask_t mode = (ezb_bdb_comm_mode_mask_t)(uintptr_t)arg;
    esp_zigbee_lock_acquire(portMAX_DELAY);
    ezb_bdb_start_top_level_commissioning(mode);
    esp_zigbee_lock_release();
}

static void schedule_commissioning(ezb_bdb_comm_mode_mask_t mode, uint32_t delay_ms)
{
    if (s_commission_timer) {
        esp_timer_stop(s_commission_timer);
        esp_timer_delete(s_commission_timer);
        s_commission_timer = NULL;
    }
    const esp_timer_create_args_t args = {
        .callback = commission_timer_cb,
        .arg      = (void *)(uintptr_t)mode,
        .name     = "zb_commission",
    };
    if (esp_timer_create(&args, &s_commission_timer) == ESP_OK) {
        esp_timer_start_once(s_commission_timer, (uint64_t)delay_ms * 1000);
    }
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
static void scan_log_start(void)
{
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
#endif

/* Runs in the Zigbee task once the device is on a network. */
static void on_joined(void)
{
    s_joined         = true;
    s_steer_retry_ms = STEER_RETRY_MIN_MS;
    ezb_nwk_set_keepalive_interval(dimmer_is_powered() ? CONFIG_ZB_POLL_ON_MS : CONFIG_ZB_POLL_OFF_MS);

    /* The light always starts off after a reboot; tell the coordinator so the UI matches. */
    ezb_zcl_attr_desc_t level_desc = ezb_zcl_get_attr_desc(LIGHT_EP, EZB_ZCL_CLUSTER_ID_LEVEL, EZB_ZCL_CLUSTER_SERVER,
                                                           EZB_ZCL_ATTR_LEVEL_CURRENT_LEVEL_ID, EZB_ZCL_STD_MANUF_CODE);
    if (level_desc) {
        uint8_t level = 0;
        if (ezb_zcl_attr_desc_get_value(level_desc, &level) == EZB_ERR_NONE && level > 0) {
            s_level = level;
        }
    }
    s_on = false;
    set_on_off_attr(false);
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
            ESP_LOGW(TAG, "%s failed (0x%02x), retrying", ezb_app_signal_to_string(type), status);
            schedule_commissioning(EZB_BDB_MODE_INITIALIZATION, 1000);
        }
    } break;

    case EZB_BDB_SIGNAL_STEERING: {
        const ezb_bdb_comm_status_t status = *(const ezb_bdb_comm_status_t *)ezb_app_signal_get_params(app_signal);
        if (status == EZB_BDB_STATUS_SUCCESS) {
            ESP_LOGI(TAG, "Joined network");
            on_joined();
        } else {
            const uint32_t delay_ms = s_steer_retry_ms;
            ESP_LOGW(TAG, "No network to join (0x%02x), next try in %lu s", status, (unsigned long)(delay_ms / 1000));
            schedule_commissioning(EZB_BDB_MODE_NETWORK_STEERING, delay_ms);
            s_steer_retry_ms = delay_ms * 2 > STEER_RETRY_MAX_MS ? STEER_RETRY_MAX_MS : delay_ms * 2;
#if CONFIG_ZB_SCAN_LOG
            if (delay_ms >= SCAN_LOG_MIN_GAP_MS) {
                scan_log_start();
            }
#endif
        }
    } break;

    case EZB_ZDO_SIGNAL_LEAVE: {
        /* Also raised when a join attempt is given up part-way, before the device was let in.
         * That retry waits long enough for a scan log that has just started to finish. */
        const bool was_joined = s_joined;
        ESP_LOGW(TAG, "%s", was_joined ? "Left the network; will look for one to join"
                                       : "Join attempt did not complete; will try again");
        s_joined = false;
        schedule_commissioning(EZB_BDB_MODE_NETWORK_STEERING, was_joined ? 2000 : JOIN_RETRY_MS);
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
