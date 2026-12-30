/*
 * Light output: BEC power switch (Q1/Q2) plus low-side PWM (Q3) with gamma-corrected fades.
 *
 * Brightness is handled on the Zigbee level scale (0..254) as a float, interpolated
 * linearly in time, and mapped through a CIE 1931 lightness curve to a 14-bit duty.
 * Interpolating in level space, not duty space, makes fades look even to the eye.
 */
#include "dimmer.h"

#include <math.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#ifdef CONFIG_PM_ENABLE
#include "esp_pm.h"
#endif

#define PWM_MODE     LEDC_LOW_SPEED_MODE
#define PWM_TIMER    LEDC_TIMER_0
#define PWM_CHANNEL  LEDC_CHANNEL_0
#define PWM_RES      LEDC_TIMER_14_BIT
#define PWM_DUTY_MAX ((1U << 14) - 1U) /* ESP32-C6 cannot output 2^res at max resolution */
#define FADE_TICK_MS 10
#define EV_OFF       BIT0

#if CONFIG_DIMMER_MAX_DUTY > 16383
#error "CONFIG_DIMMER_MAX_DUTY must be <= 16383"
#endif

typedef struct {
    uint8_t  level;
    uint32_t fade_ms;
} dimmer_cmd_t;

static const char *TAG = "dimmer";

static QueueHandle_t      s_queue;
static EventGroupHandle_t s_events;
static dimmer_power_cb_t  s_power_cb;
static volatile bool      s_powered;
static uint16_t           s_lut[255];
#ifdef CONFIG_PM_ENABLE
static esp_pm_lock_handle_t s_no_sleep_lock;
#endif

static void build_lut(void)
{
    s_lut[0] = 0;
    for (int i = 1; i <= 254; i++) {
        /* Zigbee level -> perceived lightness L* (0..100) -> relative luminance Y (CIE 1931) */
        const float lstar = 100.0f * (float)i / 254.0f;
        const float y     = (lstar <= 8.0f) ? lstar / 903.3f : powf((lstar + 16.0f) / 116.0f, 3.0f);
        const float duty  = (float)CONFIG_DIMMER_MIN_DUTY + y * (float)(CONFIG_DIMMER_MAX_DUTY - CONFIG_DIMMER_MIN_DUTY);
        s_lut[i]          = (uint16_t)lroundf(duty);
    }
}

static uint32_t level_to_duty(float level)
{
    if (level <= 0.0f) {
        return 0;
    }
    if (level >= 254.0f) {
        return s_lut[254];
    }
    const int   i    = (int)level;
    const float frac = level - (float)i;
    const float d    = (float)s_lut[i] + frac * ((float)s_lut[i + 1] - (float)s_lut[i]);
    uint32_t    duty = (uint32_t)lroundf(d);
    return duty > PWM_DUTY_MAX ? PWM_DUTY_MAX : duty;
}

static void apply_level(float level)
{
    ledc_set_duty(PWM_MODE, PWM_CHANNEL, level_to_duty(level));
    ledc_update_duty(PWM_MODE, PWM_CHANNEL);
}

static void bec_power(bool on)
{
    if (on == s_powered) {
        return;
    }
    if (on) {
#ifdef CONFIG_PM_ENABLE
        esp_pm_lock_acquire(s_no_sleep_lock); /* PWM needs the 80 MHz clock: no light sleep while lit */
#endif
        xEventGroupClearBits(s_events, EV_OFF);
        gpio_set_level(CONFIG_DIMMER_GPIO_BEC, 1);
        s_powered = true;
        ESP_LOGI(TAG, "BEC on");
        if (s_power_cb) {
            s_power_cb(true);
        }
        vTaskDelay(pdMS_TO_TICKS(CONFIG_DIMMER_BEC_SETTLE_MS));
    } else {
        apply_level(0.0f);
        gpio_set_level(CONFIG_DIMMER_GPIO_BEC, 0);
        s_powered = false;
        ESP_LOGI(TAG, "BEC off");
        if (s_power_cb) {
            s_power_cb(false);
        }
#ifdef CONFIG_PM_ENABLE
        esp_pm_lock_release(s_no_sleep_lock);
#endif
        xEventGroupSetBits(s_events, EV_OFF);
    }
}

static void dimmer_task(void *arg)
{
    float    current = 0.0f, start = 0.0f, target = 0.0f;
    int64_t  t0_us   = 0;
    uint32_t dur_ms  = 0;
    bool     fading  = false;

    for (;;) {
        dimmer_cmd_t cmd;
        if (xQueueReceive(s_queue, &cmd, fading ? pdMS_TO_TICKS(FADE_TICK_MS) : portMAX_DELAY) == pdTRUE) {
            target = (float)cmd.level;
            if (target > 0.0f && !s_powered) {
                current = 0.0f;
                apply_level(0.0f);
                bec_power(true);
                /* A newer command may have arrived while the BEC settled. */
                if (xQueueReceive(s_queue, &cmd, 0) == pdTRUE) {
                    target = (float)cmd.level;
                }
            }
            start  = current;
            t0_us  = esp_timer_get_time();
            dur_ms = cmd.fade_ms;
            fading = true;
        }

        if (fading) {
            const int64_t elapsed_ms = (esp_timer_get_time() - t0_us) / 1000;
            if (dur_ms == 0 || elapsed_ms >= (int64_t)dur_ms) {
                current = target;
                fading  = false;
            } else {
                current = start + (target - start) * ((float)elapsed_ms / (float)dur_ms);
            }
            if (s_powered) {
                apply_level(current);
            }
            if (!fading && target <= 0.0f && s_powered) {
                bec_power(false);
            }
        }
    }
}

void dimmer_gpio_safe(void)
{
    gpio_hold_dis(CONFIG_DIMMER_GPIO_BEC); /* holds may remain from deep sleep */
    gpio_hold_dis(CONFIG_DIMMER_GPIO_PWM);
    gpio_set_level(CONFIG_DIMMER_GPIO_BEC, 0);
    gpio_set_level(CONFIG_DIMMER_GPIO_PWM, 0);
    const gpio_config_t io = {
        .pin_bit_mask = BIT64(CONFIG_DIMMER_GPIO_BEC) | BIT64(CONFIG_DIMMER_GPIO_PWM),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
    gpio_set_level(CONFIG_DIMMER_GPIO_BEC, 0);
    gpio_set_level(CONFIG_DIMMER_GPIO_PWM, 0);
}

esp_err_t dimmer_init(dimmer_power_cb_t power_cb)
{
    s_power_cb = power_cb;
    build_lut();
    dimmer_gpio_safe();

    const ledc_timer_config_t timer = {
        .speed_mode      = PWM_MODE,
        .duty_resolution = PWM_RES,
        .timer_num       = PWM_TIMER,
        .freq_hz         = CONFIG_DIMMER_PWM_FREQ_HZ,
        .clk_cfg         = LEDC_USE_PLL_DIV_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "PWM timer");

    const ledc_channel_config_t channel = {
        .gpio_num   = CONFIG_DIMMER_GPIO_PWM,
        .speed_mode = PWM_MODE,
        .channel    = PWM_CHANNEL,
        .intr_type  = LEDC_INTR_DISABLE,
        .timer_sel  = PWM_TIMER,
        .duty       = 0,
        .hpoint     = 0,
        /* No PWM is needed in light sleep (we never sleep while lit), so let the
         * peripheral power domain switch off; the 100k gate pull-down keeps Q3 off. */
        .sleep_mode = LEDC_SLEEP_MODE_NO_ALIVE_ALLOW_PD,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&channel), TAG, "PWM channel");

#ifdef CONFIG_PM_ENABLE
    ESP_RETURN_ON_ERROR(esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "dimmer", &s_no_sleep_lock), TAG, "PM lock");
#endif

    s_queue  = xQueueCreate(1, sizeof(dimmer_cmd_t));
    s_events = xEventGroupCreate();
    ESP_RETURN_ON_FALSE(s_queue && s_events, ESP_ERR_NO_MEM, TAG, "queue");
    xEventGroupSetBits(s_events, EV_OFF);

    ESP_RETURN_ON_FALSE(xTaskCreate(dimmer_task, "dimmer", 3072, NULL, 6, NULL) == pdPASS, ESP_ERR_NO_MEM, TAG,
                        "task");
    ESP_LOGI(TAG, "PWM %d Hz, 14-bit, duty %d..%d", CONFIG_DIMMER_PWM_FREQ_HZ, s_lut[1], s_lut[254]);
    return ESP_OK;
}

void dimmer_set_target(uint8_t level, uint32_t fade_ms)
{
    if (level > 254) {
        level = 254;
    }
    const dimmer_cmd_t cmd = {.level = level, .fade_ms = fade_ms};
    xQueueOverwrite(s_queue, &cmd);
}

bool dimmer_is_powered(void)
{
    return s_powered;
}

bool dimmer_wait_off(uint32_t timeout_ms)
{
    const EventBits_t bits = xEventGroupWaitBits(s_events, EV_OFF, pdFALSE, pdTRUE, pdMS_TO_TICKS(timeout_ms));
    return (bits & EV_OFF) != 0;
}
