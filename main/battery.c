/*
 * Pack voltage measurement (1M/100k divider into ADC1 channel 0: GPIO0 = XIAO D0 on the
 * ESP32-C6, GPIO1 on the ESP32-H2 SuperMini),
 * rough state of charge, and a latched low-voltage cut-off.
 */
#include "battery.h"

#include "board.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#define BATT_ADC_UNIT    ADC_UNIT_1
#define BATT_ADC_CHANNEL ((adc_channel_t)CONFIG_BATT_ADC_CHANNEL) /* ch0: GPIO0 on C6, GPIO1 on H2 */
#define BATT_ADC_ATTEN   ADC_ATTEN_DB_12
#define BATT_SAMPLES     16
#define LATCH_MAGIC      0x4C56434FU /* "LVCO" */

static const char *TAG = "battery";

/* Kept across deep sleep, cleared on power-up (so unplugging the pack to charge resets it). */
static RTC_DATA_ATTR uint32_t s_cutoff_latch;

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t         s_cali;
static bool                      s_cali_ok;
static battery_report_cb_t       s_report_cb;
static battery_cutoff_cb_t       s_cutoff_cb;
static battery_is_light_on_t     s_is_light_on;

/* Resting voltage per cell (mV) to state of charge, typical NMC/NCA 18650/21700 at low load. */
static const struct {
    uint16_t mv;
    uint8_t  pct;
} SOC_TABLE[] = {
    {4200, 100}, {4100, 90}, {4000, 79}, {3900, 68}, {3800, 57}, {3700, 44},
    {3600, 30},  {3500, 18}, {3400, 10}, {3300, 5},  {3200, 2},  {3100, 0},
};

static uint8_t cell_mv_to_percent(uint32_t cell_mv)
{
    const size_t n = sizeof(SOC_TABLE) / sizeof(SOC_TABLE[0]);
    if (cell_mv >= SOC_TABLE[0].mv) {
        return 100;
    }
    for (size_t i = 1; i < n; i++) {
        if (cell_mv >= SOC_TABLE[i].mv) {
            const uint32_t span_mv  = SOC_TABLE[i - 1].mv - SOC_TABLE[i].mv;
            const uint32_t span_pct = SOC_TABLE[i - 1].pct - SOC_TABLE[i].pct;
            return (uint8_t)(SOC_TABLE[i].pct + (cell_mv - SOC_TABLE[i].mv) * span_pct / span_mv);
        }
    }
    return 0;
}

esp_err_t battery_init(void)
{
    const adc_oneshot_unit_init_cfg_t unit = {
        .unit_id  = BATT_ADC_UNIT,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_RETURN_ON_ERROR(adc_oneshot_new_unit(&unit, &s_adc), TAG, "ADC unit");

    const adc_oneshot_chan_cfg_t chan = {
        .atten    = BATT_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_RETURN_ON_ERROR(adc_oneshot_config_channel(s_adc, BATT_ADC_CHANNEL, &chan), TAG, "ADC channel");

    const adc_cali_curve_fitting_config_t cali = {
        .unit_id  = BATT_ADC_UNIT,
        .chan     = BATT_ADC_CHANNEL,
        .atten    = BATT_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    s_cali_ok = adc_cali_create_scheme_curve_fitting(&cali, &s_cali) == ESP_OK;
    if (!s_cali_ok) {
        ESP_LOGW(TAG, "No ADC calibration in eFuse; readings will be rough until calibrated in Kconfig");
    }
    return ESP_OK;
}

esp_err_t battery_read(battery_reading_t *out)
{
    ESP_RETURN_ON_FALSE(out && s_adc, ESP_ERR_INVALID_STATE, TAG, "not initialised");

    int32_t sum_mv = 0;
    for (int i = 0; i < BATT_SAMPLES; i++) {
        int raw = 0;
        ESP_RETURN_ON_ERROR(adc_oneshot_read(s_adc, BATT_ADC_CHANNEL, &raw), TAG, "ADC read");
        int mv = 0;
        if (s_cali_ok) {
            adc_cali_raw_to_voltage(s_cali, raw, &mv);
        } else {
            mv = raw * 3300 / 4095; /* uncalibrated fallback */
        }
        sum_mv += mv;
    }
    const int32_t pin_mv  = sum_mv / BATT_SAMPLES;
    int64_t       pack_mv = (int64_t)pin_mv * CONFIG_BATT_DIVIDER_RATIO_X10000 / 10000 + CONFIG_BATT_OFFSET_MV;
    if (pack_mv < 0) {
        pack_mv = 0;
    }

    out->pack_mv = (uint32_t)pack_mv;
    out->present = out->pack_mv >= CONFIG_BATT_NO_PACK_MV;
    out->percent = out->present ? cell_mv_to_percent(out->pack_mv / CONFIG_BATT_CELLS) : 0;
    return ESP_OK;
}

void battery_enter_cutoff_sleep(void)
{
    s_cutoff_latch = LATCH_MAGIC;
    ESP_LOGW(TAG, "Low-voltage cut-off: deep sleep, re-check in %d min", CONFIG_BATT_CUTOFF_RECHECK_MIN);
    board_prepare_deep_sleep();
    esp_sleep_enable_timer_wakeup((uint64_t)CONFIG_BATT_CUTOFF_RECHECK_MIN * 60ULL * 1000000ULL);
    esp_deep_sleep_start();
}

void battery_boot_check(void)
{
    battery_reading_t r;
    if (battery_read(&r) != ESP_OK) {
        return;
    }
    ESP_LOGI(TAG, "Pack %lu mV (%u%%)%s", (unsigned long)r.pack_mv, r.percent,
             r.present ? "" : " - no pack detected, cut-off disabled");
    if (!r.present) {
        return;
    }
    if (s_cutoff_latch == LATCH_MAGIC) {
        if (r.pack_mv >= CONFIG_BATT_RECOVER_MV) {
            ESP_LOGI(TAG, "Pack recharged, leaving cut-off");
            s_cutoff_latch = 0;
            return;
        }
        battery_enter_cutoff_sleep();
    }
    if (r.pack_mv < CONFIG_BATT_CUTOFF_MV) {
        ESP_LOGW(TAG, "Pack below cut-off at boot");
        battery_enter_cutoff_sleep();
    }
}

static void monitor_task(void *arg)
{
    int below = 0;
    vTaskDelay(pdMS_TO_TICKS(5000)); /* let Zigbee come up first */
    for (;;) {
        battery_reading_t r;
        if (battery_read(&r) == ESP_OK) {
            ESP_LOGI(TAG, "Pack %lu mV (%u%%)", (unsigned long)r.pack_mv, r.percent);
            if (s_report_cb) {
                s_report_cb(&r);
            }
            if (r.present && r.pack_mv < CONFIG_BATT_CUTOFF_MV) {
                below++;
                ESP_LOGW(TAG, "Below cut-off (%d/%d)", below, CONFIG_BATT_CUTOFF_COUNT);
            } else {
                below = 0;
            }
            if (below >= CONFIG_BATT_CUTOFF_COUNT) {
                if (s_cutoff_cb) {
                    s_cutoff_cb(&r);
                }
                battery_enter_cutoff_sleep();
            }
        }
        const bool lit = s_is_light_on && s_is_light_on();
        vTaskDelay(pdMS_TO_TICKS((lit ? CONFIG_BATT_INTERVAL_ON_S : CONFIG_BATT_INTERVAL_OFF_S) * 1000U));
    }
}

esp_err_t battery_start_monitor(battery_report_cb_t report_cb, battery_cutoff_cb_t cutoff_cb,
                                battery_is_light_on_t is_light_on)
{
    s_report_cb   = report_cb;
    s_cutoff_cb   = cutoff_cb;
    s_is_light_on = is_light_on;
    ESP_RETURN_ON_FALSE(xTaskCreate(monitor_task, "battery", 3072, NULL, 4, NULL) == pdPASS, ESP_ERR_NO_MEM, TAG,
                        "task");
    return ESP_OK;
}
