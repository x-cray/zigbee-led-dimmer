/* What the tests in ../../cases need from the place they run in: here, the real chip. */
#include "port.h"
#include "port_target.h"

#include "unity.h"

#include "dimmer.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

/* As in main/dimmer.c */
#define PWM_MODE    LEDC_LOW_SPEED_MODE
#define PWM_CHANNEL LEDC_CHANNEL_0

volatile int port_power_on_calls, port_power_off_calls;

static bool s_started;

static void on_power(bool powered)
{
    if (powered) {
        port_power_on_calls++;
    } else {
        port_power_off_calls++;
    }
}

void port_light_off(void)
{
    if (!s_started) {
        return;
    }
    dimmer_set_target(0, 0);
    dimmer_wait_off(1000);
    vTaskDelay(pdMS_TO_TICKS(20)); /* the dimmer's task has reported the switch-off by now */
}

void port_dimmer_start(void)
{
    if (!s_started) {
        /* Once for all tests: there is no reset between them, as there is on the host. */
        dimmer_gpio_safe();
        TEST_ASSERT_EQUAL(ESP_OK, dimmer_init(on_power));
        /* The pins are outputs only; let them be read back too. */
        gpio_input_enable(CONFIG_DIMMER_GPIO_BEC);
        gpio_input_enable(CONFIG_DIMMER_GPIO_PWM);
        s_started = true;
    }
    port_light_off();
    TEST_ASSERT_FALSE_MESSAGE(dimmer_is_powered(), "the light did not go off before the test");
    port_power_on_calls  = 0;
    port_power_off_calls = 0;
}

void port_wait_ms(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

uint32_t port_pwm_duty(void)
{
    /* The output takes a new duty at the start of the next PWM period, and ledc_get_duty()
     * gives the duty of the period that is running. A test that wakes on the same tick as a
     * fade step runs a few microseconds after it and would read the step before. So let one
     * period pass first. */
    esp_rom_delay_us(1000000 / CONFIG_DIMMER_PWM_FREQ_HZ + 50);
    return ledc_get_duty(PWM_MODE, PWM_CHANNEL);
}

int port_pin_level(int gpio)
{
    return gpio_get_level(gpio);
}
