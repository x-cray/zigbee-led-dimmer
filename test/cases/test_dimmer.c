/*
 * The light output, through dimmer.c's own interface: BEC switch, PWM duty, fades.
 *
 * These tests run on the host and on the board. On the board they drive the real pins:
 * with a pack, BEC and strip connected, the strip lights up while they run.
 */
#include "unity.h"

#include "curve.h"
#include "dimmer.h"
#include "port.h"
#include "sdkconfig.h"

#define SETTLE_MS CONFIG_DIMMER_BEC_SETTLE_MS
#define SLACK_MS  40 /* a fade ends on a 10 ms step, and the board's tick is not the host's clock */
#define FULL      CONFIG_DIMMER_MAX_DUTY

/* Switch on at a level, with no fade, and wait until the light is there. */
static void light_at(uint8_t level)
{
    dimmer_set_target(level, 0);
    port_wait_ms(SETTLE_MS + SLACK_MS);
}

TEST_CASE("dimmer: starts dark, with the BEC off", "[dimmer]")
{
    port_dimmer_start();
    TEST_ASSERT_FALSE(dimmer_is_powered());
    TEST_ASSERT_EQUAL(0, port_pin_level(CONFIG_DIMMER_GPIO_BEC));
    TEST_ASSERT_EQUAL_UINT32(0, port_pwm_duty());
}

TEST_CASE("dimmer: on switches the BEC on first and fades up once it has settled", "[dimmer]")
{
    port_dimmer_start();
    dimmer_set_target(254, 500);

    port_wait_ms(SETTLE_MS / 2);
    TEST_ASSERT_TRUE(dimmer_is_powered());
    TEST_ASSERT_EQUAL(1, port_pin_level(CONFIG_DIMMER_GPIO_BEC));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, port_pwm_duty(), "PWM while the BEC is still settling");

    port_wait_ms(SETTLE_MS / 2 + 250);
    const uint32_t half_way = port_pwm_duty();
    TEST_ASSERT_GREATER_THAN_UINT32(0, half_way);
    TEST_ASSERT_LESS_THAN_UINT32(FULL / 2, half_way); /* half the lightness is far less than half the power */

    port_wait_ms(250 + SLACK_MS);
    TEST_ASSERT_EQUAL_UINT32(FULL, port_pwm_duty());
    TEST_ASSERT_EQUAL(1, port_power_on_calls);
    TEST_ASSERT_EQUAL(0, port_power_off_calls);
    dimmer_set_target(0, 0);
}

TEST_CASE("dimmer: off fades down and only then switches the BEC off", "[dimmer]")
{
    port_dimmer_start();
    light_at(254);
    dimmer_set_target(0, 300);

    port_wait_ms(150);
    TEST_ASSERT_TRUE(dimmer_is_powered());
    TEST_ASSERT_EQUAL(1, port_pin_level(CONFIG_DIMMER_GPIO_BEC));
    TEST_ASSERT_GREATER_THAN_UINT32(0, port_pwm_duty());
    TEST_ASSERT_LESS_THAN_UINT32(FULL, port_pwm_duty());

    port_wait_ms(150 + SLACK_MS);
    TEST_ASSERT_FALSE(dimmer_is_powered());
    TEST_ASSERT_EQUAL(0, port_pin_level(CONFIG_DIMMER_GPIO_BEC));
    TEST_ASSERT_EQUAL_UINT32(0, port_pwm_duty());
    TEST_ASSERT_EQUAL(1, port_power_off_calls);
}

TEST_CASE("dimmer: a fade rises in small steps and never overshoots", "[dimmer]")
{
    port_dimmer_start();
    dimmer_set_target(200, 400);

    const uint32_t target = curve_duty(200);
    uint32_t       last   = 0;
    int            rises  = 0;
    for (int i = 0; i < 25; i++) { /* 500 ms: settle time, fade and some more */
        port_wait_ms(20);
        const uint32_t duty = port_pwm_duty();
        TEST_ASSERT_GREATER_OR_EQUAL_UINT32(last, duty);
        TEST_ASSERT_LESS_OR_EQUAL_UINT32(target + 1, duty);
        rises += duty > last;
        last   = duty;
    }
    TEST_ASSERT_UINT32_WITHIN(1, target, last);
    TEST_ASSERT_GREATER_THAN(10, rises);
    dimmer_set_target(0, 0);
}

TEST_CASE("dimmer: brightness follows the CIE 1931 lightness curve", "[dimmer]")
{
    port_dimmer_start();
    light_at(1);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32_MESSAGE(CONFIG_DIMMER_MIN_DUTY, port_pwm_duty(), "level 1 must still give light");

    uint32_t last = 0;
    for (int level = 1; level <= 254; level++) {
        dimmer_set_target((uint8_t)level, 0);
        port_wait_ms(2);
        const uint32_t duty = port_pwm_duty();
        TEST_ASSERT_UINT32_WITHIN(1, curve_duty(level), duty);
        TEST_ASSERT_GREATER_OR_EQUAL_UINT32(last, duty);
        last = duty;
    }
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(FULL, last, "level 254 is the full duty");

    /* Half the lightness (L* = 50) is 18.4 % of the full luminance. */
    dimmer_set_target(127, 0);
    port_wait_ms(2);
    TEST_ASSERT_UINT32_WITHIN(FULL / 100, FULL * 184 / 1000, port_pwm_duty());
    dimmer_set_target(0, 0);
}

TEST_CASE("dimmer: a level above 254 counts as 254", "[dimmer]")
{
    port_dimmer_start();
    light_at(255);
    TEST_ASSERT_EQUAL_UINT32(FULL, port_pwm_duty());
    dimmer_set_target(0, 0);
}

TEST_CASE("dimmer: a new target in mid-fade carries on from where the light is", "[dimmer]")
{
    port_dimmer_start();
    dimmer_set_target(254, 1000);
    port_wait_ms(SETTLE_MS + 500);
    const uint32_t before = port_pwm_duty();

    dimmer_set_target(0, 1000);
    port_wait_ms(30);
    const uint32_t after = port_pwm_duty();
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(before, after);
    TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(before * 8 / 10, after, "the light jumped when the target changed");

    port_wait_ms(1000 + SLACK_MS);
    TEST_ASSERT_FALSE(dimmer_is_powered());
    TEST_ASSERT_EQUAL_UINT32(0, port_pwm_duty());
}

TEST_CASE("dimmer: changing the level while lit leaves the BEC on", "[dimmer]")
{
    port_dimmer_start();
    light_at(200);
    dimmer_set_target(20, 100);
    port_wait_ms(100 + SLACK_MS);
    dimmer_set_target(120, 100);
    port_wait_ms(100 + SLACK_MS);

    TEST_ASSERT_UINT32_WITHIN(1, curve_duty(120), port_pwm_duty());
    TEST_ASSERT_EQUAL(1, port_pin_level(CONFIG_DIMMER_GPIO_BEC));
    TEST_ASSERT_EQUAL(1, port_power_on_calls);
    TEST_ASSERT_EQUAL(0, port_power_off_calls);
    dimmer_set_target(0, 0);
}

TEST_CASE("dimmer: dimmer_wait_off() waits for the BEC to go off", "[dimmer]")
{
    port_dimmer_start();
    TEST_ASSERT_TRUE_MESSAGE(dimmer_wait_off(100), "already off");

    light_at(100);
    TEST_ASSERT_FALSE_MESSAGE(dimmer_wait_off(100), "still lit: gives up after the time-out");

    dimmer_set_target(0, 200);
    TEST_ASSERT_TRUE(dimmer_wait_off(1000));
    TEST_ASSERT_FALSE(dimmer_is_powered());
    TEST_ASSERT_EQUAL(0, port_pin_level(CONFIG_DIMMER_GPIO_BEC));
}
