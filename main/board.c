#include "board.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "board";

void board_init(void)
{
#if !CONFIG_BOARD_XIAO_C6_RF_SWITCH
    ESP_LOGI(TAG, "No RF switch on this board");
#else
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

void board_prepare_deep_sleep(void)
{
    /* BEC switch and PWM gate low. The default pins are LP pads on both chips (C6:
     * GPIO0-7, H2: GPIO7-14), so the hold survives deep sleep; the external
     * pull-downs keep the MOSFETs off even without it. */
    gpio_set_level(CONFIG_DIMMER_GPIO_BEC, 0);
    gpio_set_level(CONFIG_DIMMER_GPIO_PWM, 0);
    gpio_hold_en(CONFIG_DIMMER_GPIO_BEC);
    gpio_hold_en(CONFIG_DIMMER_GPIO_PWM);

#if CONFIG_BOARD_XIAO_C6_RF_SWITCH
    /* Release the RF switch; the radio is off in deep sleep anyway. */
    gpio_hold_dis(BOARD_GPIO_RF_SWITCH_EN);
    gpio_hold_dis(BOARD_GPIO_RF_ANT_SELECT);
    gpio_set_direction(BOARD_GPIO_RF_SWITCH_EN, GPIO_MODE_INPUT);
    gpio_set_direction(BOARD_GPIO_RF_ANT_SELECT, GPIO_MODE_INPUT);
#endif
}
