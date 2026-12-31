/* Mock of the Zigbee library. See mock_zigbee.h for what is modelled and what is not. */
#include "mock_zigbee.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"
#include "esp_zigbee.h"
#include "ezbee/platform/log.h"
#include "ezbee/zha.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mock.h"

/* ZCL numbers that the firmware itself does not use */
#define CMD_ON_OFF_OFF            0x00
#define CMD_ON_OFF_ON             0x01
#define CMD_LEVEL_STEP            0x02
#define CMD_LEVEL_STOP            0x03
#define ZCL_STATUS_SUCCESS        0x00
#define ZCL_STATUS_UNSUP_ATTRIB   0x86
#define HA_PROFILE                0x0104

#define FIRST_START_MS   MOCK_ZB_FIRST_START_MS
#define REJOIN_OK_MS     MOCK_ZB_REJOIN_OK_MS
#define REJOIN_FAIL_MS   MOCK_ZB_REJOIN_FAIL_MS
#define SEARCH_SCAN_MS   MOCK_ZB_SEARCH_MS
#define SEARCH_JOIN_MS   MOCK_ZB_JOIN_MS
#define LOG_SCAN_MS      MOCK_ZB_SCAN_MS
#define LEVEL_STEP_MS    100
#define RSSI_UNKNOWN     127

mock_zb_t mock_zb;
int       mock_zb_reports_off_network;

/* ---- Attributes ---------------------------------------------------------- */

typedef struct {
    uint16_t id;
    uint8_t  ep; /* 0 until the cluster is put on an endpoint */
} cluster_t;

typedef struct {
    cluster_t *cluster;
    uint16_t   id;
    uint8_t    access;
    uint8_t    size;
    uint8_t    value[40];
} attr_t;

static cluster_t s_clusters[8];
static int       s_cluster_count;
static attr_t    s_attrs[16];
static int       s_attr_count;
static uint8_t   s_ep; /* the endpoint the light sits on */
static struct {
    uint8_t id;
} s_ep_desc, s_dev_desc;

static cluster_t *cluster_new(uint16_t id, uint8_t ep)
{
    cluster_t *c = &s_clusters[s_cluster_count++];
    *c           = (cluster_t){.id = id, .ep = ep};
    return c;
}

static attr_t *attr_new(cluster_t *cluster, uint16_t id, uint8_t access, const void *value, uint8_t size)
{
    attr_t *a = &s_attrs[s_attr_count++];
    *a        = (attr_t){.cluster = cluster, .id = id, .access = access, .size = size};
    memcpy(a->value, value, size);
    return a;
}

static attr_t *attr_find(uint8_t ep, uint16_t cluster, uint16_t id)
{
    for (int i = 0; i < s_attr_count; i++) {
        if (s_attrs[i].cluster->ep == ep && s_attrs[i].cluster->id == cluster && s_attrs[i].id == id) {
            return &s_attrs[i];
        }
    }
    return NULL;
}

int mock_zb_attr(uint16_t cluster, uint16_t attr)
{
    const attr_t *a = attr_find(s_ep, cluster, attr);
    return a ? a->value[0] : -1;
}

static void attr_put(uint16_t cluster, uint16_t attr, uint8_t value)
{
    attr_t *a = attr_find(s_ep, cluster, attr);
    if (a) {
        a->value[0] = value;
    }
}

bool mock_zb_light_on(void)
{
    return mock_zb_attr(EZB_ZCL_CLUSTER_ID_ON_OFF, EZB_ZCL_ATTR_ON_OFF_ON_OFF_ID) == 1;
}

uint8_t mock_zb_level(void)
{
    return (uint8_t)mock_zb_attr(EZB_ZCL_CLUSTER_ID_LEVEL, EZB_ZCL_ATTR_LEVEL_CURRENT_LEVEL_ID);
}

/* ---- Handlers of the firmware -------------------------------------------- */

typedef struct {
    ezb_app_signal_type_t type;
    const void           *params;
} signal_t;

static ezb_app_signal_handler_t       s_signal_handler;
static ezb_zcl_core_action_callback_t s_core_cb;
static ezb_zcl_raw_frame_callback_t   s_raw_cb;

void mock_zb_signal(uint16_t type, const void *params)
{
    const signal_t signal = {.type = type, .params = params};
    if (s_signal_handler) {
        s_signal_handler((const ezb_app_signal_t *)&signal);
    }
}

ezb_err_t ezb_app_signal_add_handler(ezb_app_signal_handler_t handler)
{
    s_signal_handler = handler;
    return EZB_ERR_NONE;
}

ezb_app_signal_type_t ezb_app_signal_get_type(const ezb_app_signal_t *signal)
{
    return ((const signal_t *)signal)->type;
}

const void *ezb_app_signal_get_params(const ezb_app_signal_t *signal)
{
    return ((const signal_t *)signal)->params;
}

const char *ezb_app_signal_to_string(ezb_app_signal_type_t signal)
{
    switch (signal) {
    case EZB_ZDO_SIGNAL_SKIP_STARTUP:       return "ZDO Skip Startup";
    case EZB_ZDO_SIGNAL_LEAVE:              return "ZDO Leave";
    case EZB_ZDO_SIGNAL_PARENT_LOST:        return "ZDO Parent Lost";
    case EZB_BDB_SIGNAL_DEVICE_FIRST_START: return "BDB Device First Start";
    case EZB_BDB_SIGNAL_DEVICE_REBOOT:      return "BDB Device Reboot";
    case EZB_BDB_SIGNAL_STEERING:           return "BDB Steering";
    case EZB_NWK_SIGNAL_NETWORK_STATUS:     return "NWK Network Status";
    default:                                return "Signal";
    }
}

void ezb_zcl_core_action_handler_register(ezb_zcl_core_action_callback_t cb)
{
    s_core_cb = cb;
}

void ezb_zcl_raw_command_handler_register(ezb_zcl_raw_frame_callback_t cb)
{
    s_raw_cb = cb;
}

/* ---- Level control and on/off, as the library carries them out ------------
 * For every level command the library first reports the level it has, then moves one step
 * every 100 ms: as many steps as the transition has tenths of a second, a single step at
 * once for a transition of 0. "With On/Off" switches on at the first level above 0 and off
 * at 0. A plain On or Off is such a move too, through level 0, with the level put back
 * afterwards without a report. */

static esp_timer_handle_t s_level_timer;
static struct {
    bool active;
    int  start, target, steps, done;
    bool with_on_off;
    int  restore; /* the level to put back at the end; -1: none */
} s_move;

static void notify(uint16_t cluster, uint16_t attr, uint8_t value)
{
    if (!s_core_cb) {
        return;
    }
    ezb_zcl_set_attr_value_message_t message = {
        .info         = {.dst_ep = s_ep, .cluster_id = cluster, .cluster_role = EZB_ZCL_CLUSTER_SERVER},
        .in.attribute = {.id = attr, .data = {.size = 1, .value = &value}},
    };
    s_core_cb(EZB_ZCL_CORE_SET_ATTR_VALUE_CB_ID, &message);
}

static void set_level(int level)
{
    attr_put(EZB_ZCL_CLUSTER_ID_LEVEL, EZB_ZCL_ATTR_LEVEL_CURRENT_LEVEL_ID, (uint8_t)level);
    notify(EZB_ZCL_CLUSTER_ID_LEVEL, EZB_ZCL_ATTR_LEVEL_CURRENT_LEVEL_ID, (uint8_t)level);
}

static void set_on(bool on)
{
    attr_put(EZB_ZCL_CLUSTER_ID_ON_OFF, EZB_ZCL_ATTR_ON_OFF_ON_OFF_ID, on);
    notify(EZB_ZCL_CLUSTER_ID_ON_OFF, EZB_ZCL_ATTR_ON_OFF_ON_OFF_ID, on);
}

static void affect_on_off(int level)
{
    if (level > 0 && !mock_zb_light_on()) {
        set_on(true);
    } else if (level <= 0 && mock_zb_light_on()) {
        set_on(false);
    }
}

static void move_step(void *arg)
{
    if (!s_move.active) {
        return;
    }
    s_move.done++;
    const int level = s_move.start + (s_move.target - s_move.start) * s_move.done / s_move.steps;
    if (s_move.done >= s_move.steps) {
        s_move.active = false;
    } else {
        esp_timer_start_once(s_level_timer, LEVEL_STEP_MS * 1000);
    }
    set_level(level);
    if (s_move.with_on_off) {
        affect_on_off(level);
    }
    if (!s_move.active && s_move.restore >= 0) {
        attr_put(EZB_ZCL_CLUSTER_ID_LEVEL, EZB_ZCL_ATTR_LEVEL_CURRENT_LEVEL_ID, (uint8_t)s_move.restore);
    }
}

static void move_begin(int target, int steps, bool at_once, bool with_on_off, int restore)
{
    esp_timer_stop(s_level_timer);
    s_move = (typeof(s_move)){
        .active = true, .start = mock_zb_level(), .target = target, .steps = steps, .with_on_off = with_on_off,
        .restore = restore,
    };
    set_level(s_move.start);
    if (with_on_off) {
        affect_on_off(s_move.start);
    }
    if (at_once) {
        move_step(NULL);
    } else {
        esp_timer_start_once(s_level_timer, LEVEL_STEP_MS * 1000);
    }
}

static bool s_parent_heard; /* a frame of the parent has come in since the join */

/* Hand a command to the firmware's raw-frame hook first, as the library does. */
static bool taken_by_firmware(uint16_t cluster, uint8_t cmd, uint8_t *payload, uint16_t length)
{
    if (!mock_zb.joined) {
        mock_fatal("the test sends a command to a device that is not on the network");
    }
    s_parent_heard = true;
    if (!s_raw_cb) {
        return false;
    }
    ezb_zcl_cmd_hdr_t header = {
        .src_ep = 1, .dst_ep = s_ep, .cluster_id = cluster, .profile_id = HA_PROFILE,
        .fc = EZB_ZCL_FRAME_TYPE_CLUSTER_SPECIFIC, .lqi = mock_zb.lqi, .rssi = mock_zb.rssi, .cmd_id = cmd,
    };
    const ezb_zcl_raw_frame_t frame = {.header = &header, .payload_length = length, .payload = payload};
    return s_raw_cb(&frame);
}

void mock_zb_move_to_level(uint8_t level, uint16_t transition_ds, bool with_on_off)
{
    uint8_t payload[] = {level, (uint8_t)(transition_ds & 0xff), (uint8_t)(transition_ds >> 8)};
    const uint8_t cmd =
        with_on_off ? EZB_ZCL_CMD_LEVEL_MOVE_TO_LEVEL_WITH_ON_OFF_ID : EZB_ZCL_CMD_LEVEL_MOVE_TO_LEVEL_ID;
    if (taken_by_firmware(EZB_ZCL_CLUSTER_ID_LEVEL, cmd, payload, sizeof(payload))) {
        return;
    }
    const int steps = (transition_ds == 0 || transition_ds == 0xFFFF) ? 1 : transition_ds;
    move_begin(level, steps, transition_ds == 0, with_on_off, -1);
}

void mock_zb_step(bool up, uint8_t size, uint16_t transition_ds)
{
    uint8_t payload[] = {up ? 0 : 1, size, (uint8_t)(transition_ds & 0xff), (uint8_t)(transition_ds >> 8)};
    if (taken_by_firmware(EZB_ZCL_CLUSTER_ID_LEVEL, CMD_LEVEL_STEP, payload, sizeof(payload))) {
        return;
    }
    int target = mock_zb_level() + (up ? size : -size);
    target     = target > 254 ? 254 : target < 1 ? 1 : target;
    move_begin(target, transition_ds == 0 ? 1 : transition_ds, transition_ds == 0, false, -1);
}

void mock_zb_stop(void)
{
    if (taken_by_firmware(EZB_ZCL_CLUSTER_ID_LEVEL, CMD_LEVEL_STOP, NULL, 0)) {
        return;
    }
    esp_timer_stop(s_level_timer);
    s_move.active = false;
}

void mock_zb_on(void)
{
    if (taken_by_firmware(EZB_ZCL_CLUSTER_ID_ON_OFF, CMD_ON_OFF_ON, NULL, 0) || mock_zb_light_on()) {
        return;
    }
    const int level = mock_zb_level();
    attr_put(EZB_ZCL_CLUSTER_ID_LEVEL, EZB_ZCL_ATTR_LEVEL_CURRENT_LEVEL_ID, 0); /* without a report */
    if (level == 0) {
        set_on(true);
        return;
    }
    move_begin(level, 1, false, true, -1);
}

void mock_zb_off(void)
{
    if (taken_by_firmware(EZB_ZCL_CLUSTER_ID_ON_OFF, CMD_ON_OFF_OFF, NULL, 0) || !mock_zb_light_on()) {
        return;
    }
    const int level = mock_zb_level();
    if (level == 0) {
        set_on(false);
        return;
    }
    move_begin(0, 1, false, true, level);
}

/* ---- Getting onto a network, and staying there --------------------------- */

typedef enum { TRY_NONE, TRY_FIRST_START, TRY_REJOIN, TRY_SEARCH } try_kind_t;

static esp_timer_handle_t s_try_timer, s_poll_timer, s_scan_timer;
static try_kind_t         s_try;
static bool               s_try_works;
static int64_t            s_last_answer_us;
static struct {
    int64_t ms;
    bool    search;
} s_tries[512];
static int s_try_count;

int mock_zb_tries(void)
{
    return s_try_count;
}

static int try_index(int index)
{
    const int i = index < 0 ? s_try_count + index : index;
    if (i < 0 || i >= s_try_count) {
        mock_fatal("the test asks for try %d to get onto the network, and there were %d", index, s_try_count);
    }
    return i;
}

int64_t mock_zb_try_ms(int index)
{
    return s_tries[try_index(index)].ms;
}

bool mock_zb_try_is_search(int index)
{
    return s_tries[try_index(index)].search;
}

static void now_joined(void)
{
    mock_zb.joined         = true;
    mock_zb.stored_network = true;
    s_parent_heard         = false;
    s_last_answer_us       = esp_timer_get_time();
    esp_timer_stop(s_poll_timer);
    esp_timer_start_once(s_poll_timer, (uint64_t)mock_zb.keepalive_ms * 1000);
}

static void try_done(void *arg)
{
    const try_kind_t      kind   = s_try;
    ezb_bdb_comm_status_t status = EZB_BDB_STATUS_SUCCESS;
    s_try                        = TRY_NONE;
    if (kind != TRY_FIRST_START) {
        if (s_try_works) {
            now_joined();
        } else {
            status = EZB_BDB_STATUS_NO_NETWORK;
            ezb_plat_log(EZB_LOG_LEVEL_WARN, "Comm failed in %s (0x2c3)", kind == TRY_REJOIN ? "TcRejoin" : "Join");
        }
    }
    mock_zb_signal(kind == TRY_FIRST_START ? EZB_BDB_SIGNAL_DEVICE_FIRST_START
                   : kind == TRY_REJOIN    ? EZB_BDB_SIGNAL_DEVICE_REBOOT
                                           : EZB_BDB_SIGNAL_STEERING,
                   &status);
}

ezb_err_t ezb_bdb_start_top_level_commissioning(ezb_bdb_comm_mode_mask_t mode_mask)
{
    if (mock_zb.refuse_commissioning) {
        return EZB_ERR_FAIL;
    }
    const bool search = (mode_mask & EZB_BDB_MODE_NETWORK_STEERING) != 0;
    if (s_try_count < (int)(sizeof(s_tries) / sizeof(s_tries[0]))) {
        s_tries[s_try_count].ms     = mock_now_ms();
        s_tries[s_try_count].search = search;
        s_try_count++;
    }
    if (esp_timer_stop(s_scan_timer) == ESP_OK) {
        mock_zb.scans_cut_short++;
    }
    if (mock_zb.joined) {
        return EZB_ERR_NONE; /* the library does nothing while it counts itself as joined */
    }

    /* A device is joined through if the link quality of its beacon is at least the limit.
     * For a rejoin the network does not have to be open. */
    const bool heard = mock_zb.in_range && mock_zb.beacon_lqi >= mock_zb.min_join_lqi;
    uint32_t   takes_ms;
    if (search) {
        s_try       = TRY_SEARCH;
        s_try_works = heard && mock_zb.permit_join;
        takes_ms    = SEARCH_SCAN_MS + (s_try_works ? SEARCH_JOIN_MS : 0);
    } else if (!mock_zb.stored_network) {
        s_try    = TRY_FIRST_START;
        takes_ms = FIRST_START_MS;
    } else {
        s_try       = TRY_REJOIN;
        s_try_works = heard;
        takes_ms    = heard ? REJOIN_OK_MS : REJOIN_FAIL_MS;
    }
    esp_timer_stop(s_try_timer);
    esp_timer_start_once(s_try_timer, (uint64_t)takes_ms * 1000);
    return EZB_ERR_NONE;
}

bool ezb_bdb_is_factory_new(void)
{
    return !mock_zb.stored_network;
}

/* A sleepy device asks its parent for waiting frames once every keep-alive interval. A
 * poll that the parent does not acknowledge is reported as a network status (parent link
 * failure) and, once the end-device time-out has passed without an answer, as "parent
 * lost". The next poll follows one interval later, as long as it takes. A poll that is
 * answered is not reported at all. */
static void poll(void *arg)
{
    if (!mock_zb.joined) {
        return;
    }
    esp_timer_start_once(s_poll_timer, (uint64_t)mock_zb.keepalive_ms * 1000 - mock_zb.poll_early_us);
    if (mock_zb.parent_answers) {
        s_last_answer_us = esp_timer_get_time();
        s_parent_heard   = true;
        return;
    }
    mock_zb.polls_failed++;
    mock_zb.last_failed_poll_ms = mock_now_ms();
    if (esp_timer_get_time() - s_last_answer_us >= (int64_t)mock_zb.ed_timeout_ms * 1000) {
        mock_zb_signal(EZB_ZDO_SIGNAL_PARENT_LOST, NULL);
    } else {
        const ezb_nwk_signal_network_status_params_t status = {
            .status = EZB_NWK_NETWORK_STATUS_PARENT_LINK_FAILURE, .network_addr = 0x0000};
        mock_zb_signal(EZB_NWK_SIGNAL_NETWORK_STATUS, &status);
    }
}

void mock_zb_leave(bool rejoin)
{
    const ezb_zdo_signal_leave_params_t leave = {
        .leave_type = rejoin ? EZB_ZDO_LEAVE_TYPE_REJOIN : EZB_ZDO_LEAVE_TYPE_RESET};
    mock_zb.joined = false;
    if (!rejoin) {
        mock_zb.stored_network = false;
    }
    esp_timer_stop(s_poll_timer);
    esp_timer_stop(s_level_timer);
    esp_timer_stop(s_try_timer); /* a try in progress ends here, with no signal of its own */
    s_try         = TRY_NONE;
    s_move.active = false;
    mock_zb_signal(EZB_ZDO_SIGNAL_LEAVE, &leave);
}

/* ---- Scan for the log ---------------------------------------------------- */

static ezb_nwk_active_scan_result_t   s_beacons[32];
static int                            s_beacon_count;
static ezb_nwk_active_scan_callback_t s_scan_cb;
static void                          *s_scan_ctx;

void mock_zb_beacon(uint16_t panid, uint8_t channel, uint16_t short_addr, int8_t rssi, uint8_t lqi, bool permit_join)
{
    s_beacons[s_beacon_count++] = (ezb_nwk_active_scan_result_t){
        .shortaddr = short_addr, .panid = panid, .channel_number = channel, .lqa = lqi, .rssi = rssi,
        .permit_join = permit_join, .router_capacity = true, .enddev_capacity = true,
    };
}

static void scan_done(void *arg)
{
    for (int i = 0; i < s_beacon_count; i++) {
        s_scan_cb(&s_beacons[i], s_scan_ctx);
    }
    s_scan_cb(NULL, s_scan_ctx);
}

ezb_err_t ezb_nwk_scan(const ezb_nwk_scan_req_t *req)
{
    if (s_try != TRY_NONE || esp_timer_start_once(s_scan_timer, LOG_SCAN_MS * 1000) != ESP_OK) {
        return EZB_ERR_FAIL; /* the radio is busy */
    }
    mock_zb.scans++;
    s_scan_cb  = req->active_scan_cb;
    s_scan_ctx = req->user_ctx;
    return EZB_ERR_NONE;
}

/* ---- Network data -------------------------------------------------------- */

void ezb_nwk_set_keepalive_interval(uint32_t interval)
{
    mock_zb.keepalive_ms = interval; /* counts from the next poll on */
}

uint32_t ezb_nwk_get_keepalive_interval(void)
{
    return mock_zb.keepalive_ms;
}

void ezb_nwk_set_min_join_lqi(uint8_t lqi)
{
    mock_zb.min_join_lqi = lqi;
}

uint8_t ezb_nwk_get_min_join_lqi(void)
{
    return mock_zb.min_join_lqi;
}

void ezb_nwk_set_rx_on_when_idle(bool rx_on)
{
    mock_zb.rx_on_when_idle = rx_on;
}

/* Two neighbours while joined: a router that is not the parent, then the parent. */
ezb_err_t ezb_nwk_get_next_neighbor(ezb_nwk_info_iterator_t *iterator, ezb_nwk_neighbor_info_t *nbr_info)
{
    const uintptr_t index = (uintptr_t)*iterator;
    if (!mock_zb.joined || index >= 2) {
        return EZB_ERR_NOT_FOUND;
    }
    *iterator = (void *)(index + 1);
    memset(nbr_info, 0, sizeof(*nbr_info));
    if (index == 0) {
        nbr_info->short_addr   = 0x2222;
        nbr_info->relationship = EZB_NWK_RELATIONSHIP_SIBLING;
        nbr_info->lqi          = 255;
        nbr_info->rssi         = -40;
    } else {
        nbr_info->short_addr   = 0x0000;
        nbr_info->relationship = EZB_NWK_RELATIONSHIP_PARENT;
        nbr_info->lqi          = s_parent_heard ? mock_zb.lqi : mock_zb.beacon_lqi;
        nbr_info->rssi         = s_parent_heard ? mock_zb.rssi : RSSI_UNKNOWN;
    }
    return EZB_ERR_NONE;
}

ezb_panid_t ezb_nwk_get_panid(void)
{
    return 0x1a2b;
}

uint8_t ezb_nwk_get_current_channel(void)
{
    return 15;
}

ezb_shortaddr_t ezb_nwk_get_short_address(void)
{
    return 0x3c4d;
}

ezb_err_t ezb_bdb_set_primary_channel_set(uint32_t channel_mask)
{
    mock_zb.channels = channel_mask;
    return EZB_ERR_NONE;
}

ezb_err_t ezb_bdb_set_secondary_channel_set(uint32_t channel_mask)
{
    return EZB_ERR_NONE;
}

void ezb_aps_secur_enable_distributed_security(bool enable)
{
}

/* ---- The device's description -------------------------------------------- */

ezb_af_device_desc_t ezb_af_create_device_desc(void)
{
    return &s_dev_desc;
}

ezb_af_ep_desc_t ezb_zha_create_dimmable_light(uint8_t ep_id, const ezb_zha_dimmable_light_config_t *cfg)
{
    const uint8_t on = cfg->on_off_cfg.on_off, level = cfg->level_cfg.current_level;
    const uint8_t reported = EZB_ZCL_ATTR_ACCESS_READ | EZB_ZCL_ATTR_ACCESS_REPORTING;
    s_ep                   = ep_id;
    s_ep_desc.id           = ep_id;
    cluster_new(EZB_ZCL_CLUSTER_ID_BASIC, ep_id);
    attr_new(cluster_new(EZB_ZCL_CLUSTER_ID_ON_OFF, ep_id), EZB_ZCL_ATTR_ON_OFF_ON_OFF_ID, reported, &on, 1);
    attr_new(cluster_new(EZB_ZCL_CLUSTER_ID_LEVEL, ep_id), EZB_ZCL_ATTR_LEVEL_CURRENT_LEVEL_ID, reported, &level, 1);
    return &s_ep_desc;
}

ezb_zcl_cluster_desc_t ezb_af_endpoint_get_cluster_desc(const ezb_af_ep_desc_t ep_desc, uint16_t cluster_id,
                                                        uint8_t role)
{
    for (int i = 0; i < s_cluster_count; i++) {
        if (s_clusters[i].ep == s_ep && s_clusters[i].id == cluster_id) {
            return &s_clusters[i];
        }
    }
    return NULL;
}

/* The two that the firmware sets are character strings with their length in front. */
ezb_err_t ezb_zcl_basic_cluster_desc_add_attr(ezb_zcl_cluster_desc_t cluster_desc, uint16_t attr_id, const void *value)
{
    const uint8_t *string = value;
    char          *into   = attr_id == EZB_ZCL_ATTR_BASIC_MANUFACTURER_NAME_ID ? mock_zb.manufacturer
                            : attr_id == EZB_ZCL_ATTR_BASIC_MODEL_IDENTIFIER_ID ? mock_zb.model
                                                                                : NULL;
    if (!cluster_desc || !into || string[0] > 32) {
        return EZB_ERR_FAIL;
    }
    memcpy(into, string + 1, string[0]);
    into[string[0]] = '\0';
    return EZB_ERR_NONE;
}

ezb_zcl_cluster_desc_t ezb_zcl_power_config_create_cluster_desc(const void *cluster_cfg, uint8_t role_mask)
{
    return cluster_new(EZB_ZCL_CLUSTER_ID_POWER_CONFIG, 0);
}

/* The library makes BatteryVoltage read-only, as the ZCL specification has it. */
ezb_err_t ezb_zcl_power_config_cluster_desc_add_attr(ezb_zcl_cluster_desc_t cluster_desc, uint16_t attr_id,
                                                     const void *value)
{
    const uint8_t access = attr_id == EZB_ZCL_ATTR_POWER_CONFIG_BATTERY_VOLTAGE_ID
                               ? EZB_ZCL_ATTR_ACCESS_READ
                               : EZB_ZCL_ATTR_ACCESS_READ | EZB_ZCL_ATTR_ACCESS_REPORTING;
    attr_new(cluster_desc, attr_id, access, value, 1);
    return EZB_ERR_NONE;
}

ezb_zcl_attr_desc_t ezb_zcl_cluster_get_attr_desc(const ezb_zcl_cluster_desc_t cluster_desc, uint16_t attr_id,
                                                  uint16_t manuf_code)
{
    for (int i = 0; i < s_attr_count; i++) {
        if (s_attrs[i].cluster == cluster_desc && s_attrs[i].id == attr_id) {
            return &s_attrs[i];
        }
    }
    return EZB_INVALID_ZCL_ATTR_DESC;
}

ezb_err_t ezb_zcl_attr_desc_set_access(ezb_zcl_attr_desc_t attr_desc, ezb_zcl_attr_access_t access)
{
    ((attr_t *)attr_desc)->access = access;
    return EZB_ERR_NONE;
}

ezb_err_t ezb_af_endpoint_add_cluster_desc(ezb_af_ep_desc_t ep_desc, ezb_zcl_cluster_desc_t cluster_desc)
{
    ((cluster_t *)cluster_desc)->ep = s_ep;
    return EZB_ERR_NONE;
}

ezb_err_t ezb_af_device_add_endpoint_desc(ezb_af_device_desc_t dev_desc, ezb_af_ep_desc_t ep_desc)
{
    return EZB_ERR_NONE;
}

ezb_err_t ezb_af_device_desc_register(ezb_af_device_desc_t dev_desc)
{
    mock_zb.device_registered = true;
    return EZB_ERR_NONE;
}

ezb_zcl_attr_desc_t ezb_zcl_get_attr_desc(uint8_t ep_id, uint16_t cluster_id, uint8_t role, uint16_t attr_id,
                                          uint16_t manuf_code)
{
    return attr_find(ep_id, cluster_id, attr_id);
}

ezb_err_t ezb_zcl_attr_desc_get_value(ezb_zcl_attr_desc_t attr_desc, void *value)
{
    const attr_t *a = attr_desc;
    memcpy(value, a->value, a->size);
    return EZB_ERR_NONE;
}

/* A value the firmware sets itself is stored, and not handed back through the callback. */
ezb_zcl_status_t ezb_zcl_set_attr_value(uint8_t ep_id, uint16_t cluster_id, uint8_t cluster_role, uint16_t attr_id,
                                        uint16_t manuf_code, void *value, bool check_access)
{
    attr_t *a = attr_find(ep_id, cluster_id, attr_id);
    if (!a) {
        return ZCL_STATUS_UNSUP_ATTRIB;
    }
    memcpy(a->value, value, a->size);
    return ZCL_STATUS_SUCCESS;
}

/* ---- Reports ------------------------------------------------------------- */

static struct {
    uint16_t cluster, attr;
    uint8_t  value;
} s_reports[2048];
static int s_report_count;

/* The library refuses to report an attribute that is not marked as reportable. */
ezb_err_t ezb_zcl_report_attr_cmd_req(const ezb_zcl_report_attr_cmd_t *cmd_req)
{
    const attr_t *a = attr_find(cmd_req->cmd_ctrl.src_ep, cmd_req->cmd_ctrl.cluster_id, cmd_req->payload.attr_id);
    if (!a || !(a->access & EZB_ZCL_ATTR_ACCESS_REPORTING)) {
        return EZB_ERR_NOT_FOUND;
    }
    if (!mock_zb.joined) {
        mock_zb_reports_off_network++;
        return EZB_ERR_FAIL;
    }
    if (s_report_count < (int)(sizeof(s_reports) / sizeof(s_reports[0]))) {
        s_reports[s_report_count].cluster = cmd_req->cmd_ctrl.cluster_id;
        s_reports[s_report_count].attr    = cmd_req->payload.attr_id;
        s_reports[s_report_count].value   = a->value[0];
        s_report_count++;
    }
    return EZB_ERR_NONE;
}

int mock_zb_reports(uint16_t cluster, uint16_t attr)
{
    int count = 0;
    for (int i = 0; i < s_report_count; i++) {
        count += s_reports[i].cluster == cluster && s_reports[i].attr == attr;
    }
    return count;
}

int mock_zb_last_report(uint16_t cluster, uint16_t attr)
{
    for (int i = s_report_count - 1; i >= 0; i--) {
        if (s_reports[i].cluster == cluster && s_reports[i].attr == attr) {
            return s_reports[i].value;
        }
    }
    return -1;
}

/* ---- The stack itself ---------------------------------------------------- */

esp_err_t esp_zigbee_init(const esp_zigbee_config_t *config)
{
    const uint8_t timeout = config->device_config.zed_config.ed_timeout;
    if (mock_hw.nvs_erases) {
        mock_zb.stored_network = false; /* the network data is kept in NVS */
    }
    mock_zb.ed_timeout_ms = timeout == EZB_NWK_ED_TIMEOUT_10SEC ? 10000 : (60000u << timeout);
    mock_zb.keepalive_ms  = config->device_config.zed_config.keep_alive;
    return ESP_OK;
}

esp_err_t esp_zigbee_start(bool autostart)
{
    mock_zb.started = true;
    if (mock_zb.stored_level >= 0) {
        attr_put(EZB_ZCL_CLUSTER_ID_LEVEL, EZB_ZCL_ATTR_LEVEL_CURRENT_LEVEL_ID, (uint8_t)mock_zb.stored_level);
    }
    return ESP_OK;
}

bool esp_zigbee_is_started(void)
{
    return mock_zb.started;
}

/* On the chip this runs the stack and never comes back. Here the stack's work is done by
 * timers, so all that is left for the task is the first signal. */
esp_err_t esp_zigbee_launch_mainloop(void)
{
    mock_zb_signal(EZB_ZDO_SIGNAL_SKIP_STARTUP, NULL);
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}

esp_err_t esp_zigbee_deinit(void)
{
    return ESP_OK;
}

bool esp_zigbee_lock_acquire(TickType_t block_ticks)
{
    return true;
}

void esp_zigbee_lock_release(void)
{
}

void mock_zb_reset(void)
{
    memset(&mock_zb, 0, sizeof(mock_zb));
    mock_zb.in_range       = true;
    mock_zb.permit_join    = true;
    mock_zb.beacon_lqi     = 255;
    mock_zb.rssi           = -60;
    mock_zb.lqi            = 200;
    mock_zb.parent_answers = true;
    mock_zb.stored_level   = -1;
    mock_zb.min_join_lqi   = 75; /* the library's own limit, until the firmware sets one */

    s_cluster_count = s_attr_count = s_report_count = s_try_count = s_beacon_count = 0;
    mock_zb_reports_off_network                                                  = 0;
    s_signal_handler = NULL;
    s_core_cb        = NULL;
    s_raw_cb         = NULL;
    s_try            = TRY_NONE;
    s_move.active    = false;

    const esp_timer_create_args_t level = {.callback = move_step}, try = {.callback = try_done},
                                  polls = {.callback = poll}, scan = {.callback = scan_done};
    esp_timer_create(&level, &s_level_timer);
    esp_timer_create(&try, &s_try_timer);
    esp_timer_create(&polls, &s_poll_timer);
    esp_timer_create(&scan, &s_scan_timer);
}
