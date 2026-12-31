/*
 * The light output, for what only the mocked chip can show: exact timing, pin holds, power
 * management locks. The tests that also run on the board are in ../cases/test_dimmer.c.
 */
#include "unity.h"

#include "curve.h"
#include "dimmer.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "mock.h"
#include "sdkconfig.h"

#define BEC    CONFIG_DIMMER_GPIO_BEC
#define PWM    CONFIG_DIMMER_GPIO_PWM
#define SETTLE CONFIG_DIMMER_BEC_SETTLE_MS
#define FULL   CONFIG_DIMMER_MAX_DUTY

static void start(void)
{
    dimmer_gpio_safe();
    TEST_ASSERT_EQUAL(ESP_OK, dimmer_init(NULL));
    mock_wait_ms(0);
}

TEST_CASE("dimmer: the PWM frequency fits the 14-bit timer", "[dimmer]")
{
    /* The mock refuses what the chip refuses: more than 80 MHz / 2^14 = 4882 Hz. */
    TEST_ASSERT_EQUAL(ESP_OK, dimmer_init(NULL));
    TEST_ASSERT_EQUAL_UINT32(CONFIG_DIMMER_PWM_FREQ_HZ, mock_hw.pwm_freq_hz);
    TEST_ASSERT_TRUE(mock_hw.pwm_ready);
    TEST_ASSERT_TRUE(mock_task_exists("dimmer"));
}

TEST_CASE("dimmer: timeline of switching on", "[dimmer]")
{
    start();
    const int64_t t0 = mock_now_ms();
    dimmer_set_target(254, 500);
    mock_wait_ms(1000);

    TEST_ASSERT_EQUAL_INT64(t0, mock_pin_ms(BEC, 1));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, mock_pwm_at_ms(t0 + SETTLE), "no light until the BEC has settled");
    TEST_ASSERT_GREATER_THAN_UINT32(0, mock_pwm_at_ms(t0 + SETTLE + 10));
    TEST_ASSERT_LESS_THAN_UINT32(FULL, mock_pwm_at_ms(t0 + SETTLE + 490));
    TEST_ASSERT_EQUAL_UINT32(FULL, mock_pwm_at_ms(t0 + SETTLE + 500));
    TEST_ASSERT_GREATER_OR_EQUAL(50, mock_pwm_changes()); /* a step every 10 ms */
}

TEST_CASE("dimmer: a fade is even in lightness, not in power", "[dimmer]")
{
    start();
    dimmer_set_target(254, 0);
    mock_wait_ms(SETTLE + 20);
    const int64_t t0 = mock_now_ms();
    dimmer_set_target(0, 1000);
    mock_wait_ms(1100);

    /* A quarter, half and three quarters of the way down in level */
    TEST_ASSERT_UINT32_WITHIN(1, curve_duty(254 * 0.75), mock_pwm_at_ms(t0 + 250));
    TEST_ASSERT_UINT32_WITHIN(1, curve_duty(254 * 0.50), mock_pwm_at_ms(t0 + 500));
    TEST_ASSERT_UINT32_WITHIN(1, curve_duty(254 * 0.25), mock_pwm_at_ms(t0 + 750));
    TEST_ASSERT_EQUAL_UINT32(0, mock_pwm_at_ms(t0 + 1000));
    TEST_ASSERT_EQUAL_INT64(t0 + 1000, mock_pin_ms(BEC, 0));
}

TEST_CASE("dimmer: a command that comes while the BEC settles replaces the first", "[dimmer]")
{
    start();
    const int64_t t0 = mock_now_ms();
    dimmer_set_target(254, 1000);
    mock_wait_ms(SETTLE / 2);
    dimmer_set_target(10, 0);
    mock_wait_ms(200);

    TEST_ASSERT_EQUAL_UINT32(curve_duty(10), mock_hw.pwm_duty);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(curve_duty(10), mock_pwm_peak(t0, mock_now_ms()), "the light went past the new target");
}

TEST_CASE("dimmer: switching off without a fade is done within one step", "[dimmer]")
{
    start();
    dimmer_set_target(200, 0);
    mock_wait_ms(SETTLE + 20);
    const int64_t t0 = mock_now_ms();
    dimmer_set_target(0, 0);
    mock_wait_ms(10);

    TEST_ASSERT_FALSE(dimmer_is_powered());
    TEST_ASSERT_EQUAL_UINT32(0, mock_hw.pwm_duty);
    TEST_ASSERT_EQUAL_INT64(t0, mock_pin_ms(BEC, 0));
}

TEST_CASE("dimmer: light sleep is held off exactly while the BEC is on", "[dimmer][sleep]")
{
    start();
    TEST_ASSERT_EQUAL(0, mock_hw.no_light_sleep_locks);

    dimmer_set_target(100, 300);
    mock_wait_ms(10);
    TEST_ASSERT_EQUAL_MESSAGE(1, mock_hw.no_light_sleep_locks, "the PWM stops in light sleep");
    mock_wait_ms(2000);
    TEST_ASSERT_EQUAL(1, mock_hw.no_light_sleep_locks);

    dimmer_set_target(0, 300);
    mock_wait_ms(290);
    TEST_ASSERT_EQUAL(1, mock_hw.no_light_sleep_locks);
    mock_wait_ms(20);
    TEST_ASSERT_EQUAL(0, mock_hw.no_light_sleep_locks);

    dimmer_set_target(50, 0); /* and again: the lock is not left taken twice or given back twice */
    mock_wait_ms(100);
    dimmer_set_target(0, 0);
    mock_wait_ms(100);
    TEST_ASSERT_EQUAL(0, mock_hw.no_light_sleep_locks);
}

TEST_CASE("dimmer: a target of 0 while dark does not switch the BEC on", "[dimmer]")
{
    start();
    dimmer_set_target(0, 500);
    mock_wait_ms(1000);
    TEST_ASSERT_EQUAL_INT64_MESSAGE(-1, mock_pin_ms(BEC, 1), "the BEC was switched on");
    TEST_ASSERT_EQUAL(0, mock_pwm_changes());
}

TEST_CASE("dimmer: after deep sleep both gates are let go of low", "[dimmer][sleep]")
{
    /* As the cut-off leaves them: low and held. */
    gpio_set_level(BEC, 0);
    gpio_set_level(PWM, 0);
    gpio_hold_en(BEC);
    gpio_hold_en(PWM);
    mock_boot(MOCK_BOOT_WAKE);
    TEST_ASSERT_TRUE(mock_hw.pin_hold[BEC]);

    dimmer_gpio_safe();
    TEST_ASSERT_FALSE(mock_hw.pin_hold[BEC]);
    TEST_ASSERT_FALSE(mock_hw.pin_hold[PWM]);
    TEST_ASSERT_TRUE(mock_hw.pin_output[BEC]);
    TEST_ASSERT_TRUE(mock_hw.pin_output[PWM]);
    TEST_ASSERT_EQUAL_INT64(-1, mock_pin_ms(BEC, 1));
    TEST_ASSERT_EQUAL_INT64(-1, mock_pin_ms(PWM, 1));

    /* And the BEC switch works again: a hold left in place would keep the pad low. */
    TEST_ASSERT_EQUAL(ESP_OK, dimmer_init(NULL));
    dimmer_set_target(254, 0);
    mock_wait_ms(SETTLE + 20);
    TEST_ASSERT_EQUAL(1, mock_hw.pin_level[BEC]);
}
