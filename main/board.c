#include "board.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED
#include "driver/usb_serial_jtag.h"
#endif
#if CONFIG_PM_ENABLE
#include "esp_pm.h"
#endif

#if !CONFIG_IDF_TARGET_ESP32C6
#error "This firmware is for the Seeed XIAO ESP32-C6: idf.py set-target esp32c6"
#endif

static const char *TAG = "board";

void board_init(void)
{
    /* Undo holds left from a previous deep sleep before reconfiguring. */
    gpio_hold_dis(BOARD_GPIO_RF_SWITCH_EN);
    gpio_hold_dis(BOARD_GPIO_RF_ANT_SELECT);

    gpio_set_level(BOARD_GPIO_RF_SWITCH_EN, 0);
    gpio_set_level(BOARD_GPIO_RF_ANT_SELECT, 0);
    const gpio_config_t io = {
        .pin_bit_mask = BIT64(BOARD_GPIO_RF_SWITCH_EN) | BIT64(BOARD_GPIO_RF_ANT_SELECT),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));
    gpio_set_level(BOARD_GPIO_RF_SWITCH_EN, 0);
    gpio_set_level(BOARD_GPIO_RF_ANT_SELECT, 0);

    /* These never change, so hold them; otherwise they can float while peripherals
     * are powered down in light sleep. */
    gpio_hold_en(BOARD_GPIO_RF_SWITCH_EN);
    gpio_hold_en(BOARD_GPIO_RF_ANT_SELECT);
    ESP_LOGI(TAG, "Onboard ceramic antenna selected");
}

bool board_usb_host_connected(void)
{
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED
    return usb_serial_jtag_is_connected();
#else
    return false;
#endif
}

bool board_boot_button_held(uint32_t window_ms, uint32_t hold_ms)
{
    const gpio_config_t io = {
        .pin_bit_mask = BIT64(BOARD_GPIO_BOOT_BUTTON),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);

    const int64_t window_end = esp_timer_get_time() + (int64_t)window_ms * 1000;
    while (esp_timer_get_time() < window_end) {
        if (gpio_get_level(BOARD_GPIO_BOOT_BUTTON) == 0) {
            ESP_LOGW(TAG, "BOOT pressed: keep holding %lu ms for a Zigbee factory reset", (unsigned long)hold_ms);
            const int64_t hold_end = esp_timer_get_time() + (int64_t)hold_ms * 1000;
            while (esp_timer_get_time() < hold_end) {
                if (gpio_get_level(BOARD_GPIO_BOOT_BUTTON) != 0) {
                    ESP_LOGI(TAG, "BOOT released early, no reset");
                    return false;
                }
                vTaskDelay(pdMS_TO_TICKS(20));
            }
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return false;
}

#if CONFIG_PM_ENABLE && CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED

/*
 * ESP-IDF already holds light sleep off while it sees a USB host (USJ_NO_AUTO_LS_ON_CONNECTION),
 * but it lets go as soon as a few ticks pass without a start-of-frame packet, which can
 * also happen with the host still there. One light sleep is then enough to kill the USB
 * port for good: the host keeps the device listed, yet no data passes and the board
 * cannot be flashed without the BOOT button. This lock does not depend on that
 * moment-to-moment reading: the host is looked for once, over the first seconds after boot.
 */
#define USB_GUARD_SAMPLE_MS 500
#define USB_GUARD_SAMPLES   10
#define USB_GUARD_MIN_HITS  2

static esp_pm_lock_handle_t s_usb_guard_lock;
static esp_timer_handle_t   s_usb_guard_timer;
static uint8_t              s_usb_guard_samples;
static uint8_t              s_usb_guard_hits;

static void usb_guard_sample(void *arg)
{
    if (board_usb_host_connected()) {
        s_usb_guard_hits++;
    }
    if (++s_usb_guard_samples < USB_GUARD_SAMPLES) {
        return;
    }
    esp_timer_stop(s_usb_guard_timer);
    if (s_usb_guard_hits >= USB_GUARD_MIN_HITS) {
        ESP_LOGW(TAG, "USB host connected: light sleep stays off until the next reset");
    } else {
        esp_pm_lock_release(s_usb_guard_lock);
        ESP_LOGI(TAG, "No USB host: light sleep allowed");
    }
}

void board_usb_guard_start(void)
{
    const esp_timer_create_args_t args = {
        .callback = usb_guard_sample,
        .name     = "usb_guard",
    };
    ESP_ERROR_CHECK(esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "usb_guard", &s_usb_guard_lock));
    ESP_ERROR_CHECK(esp_pm_lock_acquire(s_usb_guard_lock));
    ESP_ERROR_CHECK(esp_timer_create(&args, &s_usb_guard_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(s_usb_guard_timer, (uint64_t)USB_GUARD_SAMPLE_MS * 1000));
}

#else

void board_usb_guard_start(void)
{
}

#endif

void board_prepare_deep_sleep(void)
{
    /* BEC switch and PWM gate low, and held there until dimmer_gpio_safe() releases the
     * hold at the next boot. The default pins are LP pads (GPIO0 to 7 on the ESP32-C6), so
     * the hold survives deep sleep; the external pull-downs keep the MOSFETs off even
     * without it. */
    gpio_set_level(CONFIG_DIMMER_GPIO_BEC, 0);
    gpio_set_level(CONFIG_DIMMER_GPIO_PWM, 0);
    gpio_hold_en(CONFIG_DIMMER_GPIO_BEC);
    gpio_hold_en(CONFIG_DIMMER_GPIO_PWM);

    /* Release the RF switch; the radio is off in deep sleep anyway. */
    gpio_hold_dis(BOARD_GPIO_RF_SWITCH_EN);
    gpio_hold_dis(BOARD_GPIO_RF_ANT_SELECT);
    gpio_set_direction(BOARD_GPIO_RF_SWITCH_EN, GPIO_MODE_INPUT);
    gpio_set_direction(BOARD_GPIO_RF_ANT_SELECT, GPIO_MODE_INPUT);
}
