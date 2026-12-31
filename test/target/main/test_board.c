/*
 * What only the real chip can show: that the PWM timer takes its settings, that the pin
 * carries the duty, that the ADC reads, and that USB and the BOOT button read as expected.
 */
#include <stdio.h>

#include "unity.h"

#include "battery.h"
#include "board.h"
#include "curve.h"
#include "dimmer.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "port.h"
#include "sdkconfig.h"

/* As in main/dimmer.c */
#define PWM_MODE  LEDC_LOW_SPEED_MODE
#define PWM_TIMER LEDC_TIMER_0

TEST_CASE("board: the PWM timer runs at the configured frequency", "[board]")
{
    /* 14 bits need 80 MHz / 16384 = 4882 Hz or less; a timer that cannot be set up stops the firmware at boot. */
    port_dimmer_start();
    TEST_ASSERT_UINT32_WITHIN(CONFIG_DIMMER_PWM_FREQ_HZ / 100, CONFIG_DIMMER_PWM_FREQ_HZ, ledc_get_freq(PWM_MODE, PWM_TIMER));
}

/* The share of samples, in percent, at which the PWM pin reads high. */
static int pwm_pin_high_percent(void)
{
    enum { SAMPLES = 4000 };
    int high = 0;
    for (int i = 0; i < SAMPLES; i++) {
        high += gpio_get_level(CONFIG_DIMMER_GPIO_PWM);
        esp_rom_delay_us(37); /* not a fraction of the PWM period (205 us), so the samples spread over it */
    }
    return high * 100 / SAMPLES;
}

TEST_CASE("board: the PWM pin carries the duty that was set", "[board]")
{
    port_dimmer_start();
    TEST_ASSERT_EQUAL_MESSAGE(0, pwm_pin_high_percent(), "the gate of the strip's MOSFET is not low while dark");

    static const uint8_t levels[] = {127, 200, 254};
    for (size_t i = 0; i < sizeof(levels) / sizeof(levels[0]); i++) {
        dimmer_set_target(levels[i], 0);
        port_wait_ms(CONFIG_DIMMER_BEC_SETTLE_MS + 40);
        const int expected = (int)(curve_duty(levels[i]) * 100 / 16384);
        const int measured = pwm_pin_high_percent();
        printf("level %u: duty %d %%, pin high in %d %% of the samples\n", levels[i], expected, measured);
        TEST_ASSERT_INT_WITHIN(8, expected, measured);
    }
    dimmer_set_target(0, 0);
}

static volatile int      s_reports;
static battery_reading_t s_reading;

static void on_report(const battery_reading_t *r)
{
    s_reading = *r;
    s_reports++;
}

/* The firmware would switch off and go to deep sleep here. The test app must not: deep
 * sleep switches the USB port off. Not coming back keeps the monitor from going on. */
static void on_cutoff(const battery_reading_t *r)
{
    printf("Pack %lu mV: the firmware would cut off here; the test app only says so.\n", (unsigned long)r->pack_mv);
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}

TEST_CASE("board: the battery monitor reads the ADC and reports", "[board]")
{
    TEST_ASSERT_EQUAL(ESP_OK, battery_init());
    TEST_ASSERT_EQUAL(ESP_OK, battery_start_monitor(on_report, on_cutoff, dimmer_is_powered));
    for (int i = 0; i < 70 && !s_reports; i++) { /* the first reading comes after 5 s */
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    TEST_ASSERT_EQUAL_MESSAGE(1, s_reports, "no reading within 7 s");
    printf("Pack reads %lu mV, %u %%, %s\n", (unsigned long)s_reading.pack_mv, s_reading.percent,
           s_reading.present ? "pack present" : "no pack (below the 'no pack' level)");
    /* 3.3 V at the pin is the most the ADC can see: 36.3 V at the pack. */
    TEST_ASSERT_LESS_THAN_UINT32(36400, s_reading.pack_mv);
    TEST_ASSERT_LESS_OR_EQUAL_UINT8(100, s_reading.percent);
    TEST_ASSERT_EQUAL(s_reading.pack_mv >= CONFIG_BATT_NO_PACK_MV, s_reading.present);
}

TEST_CASE("board: a USB host is seen", "[board]")
{
    /* The results are read over USB, so there is one. This is what keeps the firmware awake and flashable. */
    TEST_ASSERT_TRUE(board_usb_host_connected());
}

TEST_CASE("board: the BOOT button reads as not pressed", "[board]")
{
    TEST_ASSERT_FALSE_MESSAGE(board_boot_button_held(300, 200), "keep your hands off the BOOT button for this one");
}
