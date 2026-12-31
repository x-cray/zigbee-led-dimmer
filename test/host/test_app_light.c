/*
 * What the strip does for each command from Home Assistant: the whole firmware, with the
 * Zigbee library's way of carrying out a level change as the mock models it.
 *
 * Times: a light that is on starts a fade at once; from off the BEC is switched on first
 * and the fade starts SETTLE_MS later. A plain On or Off reaches the firmware one of the
 * stack's steps (100 ms) after the command.
 */
#include "app.h"

#define END (mock_now_ms())

/* How often a level change of the stack was followed by the dimmer */
static int steps_followed(void)
{
    return mock_log_count("ms)") - mock_log_count("On/Off ->");
}

TEST_CASE("light: on, from off, fades up to the brightness from before", "[app][light]")
{
    app_boot_paired(200);
    const int64_t t0 = mock_now_ms();
    mock_zb_on();
    mock_wait_ms(3000);

    TEST_ASSERT_EQUAL_INT64(t0 + STACK_STEP, mock_pin_ms(BEC, 1));
    TEST_ASSERT_LESS_THAN_UINT32(curve_duty(200), mock_pwm_at_ms(t0 + STACK_STEP + SETTLE_MS + ON_FADE - 10));
    TEST_ASSERT_EQUAL_UINT32(curve_duty(200), mock_pwm_at_ms(t0 + STACK_STEP + SETTLE_MS + ON_FADE));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(curve_duty(200), mock_pwm_peak(t0, END), "brighter than asked for on the way");
    TEST_ASSERT_TRUE(mock_log_has("On/Off -> on (fade 500 ms)"));
    assert_light_matches_stack();
}

TEST_CASE("light: off fades out over 500 ms, and the stack keeps the brightness", "[app][light]")
{
    app_boot_lit(200);
    const int64_t t0 = mock_now_ms();
    mock_zb_off();
    mock_wait_ms(3000);

    TEST_ASSERT_UINT32_WITHIN(1, curve_duty(100), mock_pwm_at_ms(t0 + STACK_STEP + OFF_FADE / 2));
    TEST_ASSERT_EQUAL_INT64(t0 + STACK_STEP + OFF_FADE, mock_pin_ms(BEC, 0));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(curve_duty(200), mock_pwm_peak(t0, END), "a flash on the way out");
    TEST_ASSERT_TRUE(mock_log_has("On/Off -> off (fade 500 ms)"));
    TEST_ASSERT_EQUAL_UINT8(200, mock_zb_level());
    assert_light_matches_stack();
}

TEST_CASE("light: the brightness stored in the stack is picked up after a reboot", "[app][light]")
{
    app_boot_paired(77);
    mock_zb_on();
    mock_wait_ms(2000);
    TEST_ASSERT_EQUAL_UINT32(curve_duty(77), mock_hw.pwm_duty);
}

TEST_CASE("light: after a reboot with brightness 0 stored, on gives the lowest brightness, not full", "[app][light]")
{
    /* A brightness of 0 is what a move to level 0 leaves in the stack. Switched on from
     * there the stack reports no level at all, only "on". */
    app_boot_paired(0);
    const int64_t t0 = mock_now_ms();
    mock_zb_on();
    mock_wait_ms(3000);

    TEST_ASSERT_EQUAL_UINT32_MESSAGE(curve_duty(1), mock_pwm_peak(t0, END), "brighter than the stack's brightness");
    TEST_ASSERT_EQUAL(1, mock_hw.pin_level[BEC]);
    assert_light_matches_stack();
}

TEST_CASE("light: a new brightness with no transition time takes the 300 ms minimum", "[app][light]")
{
    app_boot_lit(200);
    const int64_t t0 = mock_now_ms();
    mock_zb_move_to_level(50, 0, true);
    mock_wait_ms(3000);

    TEST_ASSERT_UINT32_WITHIN(1, curve_duty(125), mock_pwm_at_ms(t0 + MIN_FADE / 2));
    TEST_ASSERT_EQUAL_UINT32(curve_duty(50), mock_pwm_at_ms(t0 + MIN_FADE));
    TEST_ASSERT_EQUAL(1, mock_log_count("fading to 50 over 300 ms"));
    assert_light_matches_stack();
}

TEST_CASE("light: a new brightness over 1 s is one even fade, not the stack's ten steps", "[app][light]")
{
    app_boot_lit(200);
    int64_t t0 = mock_now_ms();
    mock_zb_move_to_level(50, 10, true);
    mock_wait_ms(3000);

    TEST_ASSERT_UINT32_WITHIN(1, curve_duty(162.5), mock_pwm_at_ms(t0 + 250));
    TEST_ASSERT_UINT32_WITHIN(1, curve_duty(125), mock_pwm_at_ms(t0 + 500));
    TEST_ASSERT_UINT32_WITHIN(1, curve_duty(87.5), mock_pwm_at_ms(t0 + 750));
    TEST_ASSERT_EQUAL_UINT32(curve_duty(50), mock_pwm_at_ms(t0 + 1000));
    TEST_ASSERT_EQUAL(1, mock_log_count("fading to"));
    assert_light_matches_stack();

    /* The same for the command that leaves on and off alone */
    t0 = mock_now_ms();
    mock_zb_move_to_level(150, 10, false);
    mock_wait_ms(3000);
    TEST_ASSERT_UINT32_WITHIN(1, curve_duty(100), mock_pwm_at_ms(t0 + 500));
    TEST_ASSERT_EQUAL_UINT32(curve_duty(150), mock_pwm_at_ms(t0 + 1000));
    assert_light_matches_stack();
}

TEST_CASE("light: on with a brightness comes up from dark, not from the brightness before", "[app][light]")
{
    /* The stack starts such a move at the level it has stored, here full. */
    app_boot_paired(254);
    const int64_t t0 = mock_now_ms();
    mock_zb_move_to_level(25, 0, true);
    mock_wait_ms(3000);

    TEST_ASSERT_EQUAL_INT64(t0, mock_pin_ms(BEC, 1));
    TEST_ASSERT_EQUAL_UINT32(curve_duty(25), mock_pwm_at_ms(t0 + SETTLE_MS + MIN_FADE));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(curve_duty(25), mock_pwm_peak(t0, END), "a flash at the old brightness");
    assert_light_matches_stack();
}

TEST_CASE("light: on with a brightness over 2 s is one fade from dark", "[app][light]")
{
    app_boot_paired(254);
    const int64_t t0 = mock_now_ms();
    mock_zb_move_to_level(25, 20, true);
    mock_wait_ms(4000);

    TEST_ASSERT_UINT32_WITHIN(1, curve_duty(12.5), mock_pwm_at_ms(t0 + SETTLE_MS + 1000));
    TEST_ASSERT_EQUAL_UINT32(curve_duty(25), mock_pwm_at_ms(t0 + SETTLE_MS + 2000));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(curve_duty(25), mock_pwm_peak(t0, END), "a flash at the old brightness");
    assert_light_matches_stack();
}

TEST_CASE("light: a wake-up light rises for a whole minute", "[app][light]")
{
    app_boot_paired(254);
    const int64_t t0 = mock_now_ms();
    mock_zb_move_to_level(254, 600, true);
    mock_wait_ms(70 * 1000);

    TEST_ASSERT_UINT32_WITHIN(2, curve_duty(254 * 0.25), mock_pwm_at_ms(t0 + SETTLE_MS + 15000));
    TEST_ASSERT_UINT32_WITHIN(2, curve_duty(254 * 0.50), mock_pwm_at_ms(t0 + SETTLE_MS + 30000));
    TEST_ASSERT_UINT32_WITHIN(2, curve_duty(254 * 0.75), mock_pwm_at_ms(t0 + SETTLE_MS + 45000));
    TEST_ASSERT_LESS_THAN_UINT32(CONFIG_DIMMER_MAX_DUTY, mock_pwm_at_ms(t0 + SETTLE_MS + 59900));
    TEST_ASSERT_EQUAL_UINT32(CONFIG_DIMMER_MAX_DUTY, mock_pwm_at_ms(t0 + SETTLE_MS + 60000));
    assert_light_matches_stack();
}

TEST_CASE("light: the default transition time (0xFFFF) is the 500 ms on-fade", "[app][light]")
{
    app_boot_paired(254);
    const int64_t t0 = mock_now_ms();
    mock_zb_move_to_level(100, 0xFFFF, true);
    mock_wait_ms(3000);

    TEST_ASSERT_LESS_THAN_UINT32(curve_duty(100), mock_pwm_at_ms(t0 + SETTLE_MS + ON_FADE - 10));
    TEST_ASSERT_EQUAL_UINT32(curve_duty(100), mock_pwm_at_ms(t0 + SETTLE_MS + ON_FADE));
    assert_light_matches_stack();
}

TEST_CASE("light: off in the middle of a fade goes out from where the light is", "[app][light]")
{
    app_boot_lit(200);
    mock_zb_move_to_level(50, 30, true);
    mock_wait_ms(1000);
    const int64_t  t1    = mock_now_ms();
    const uint32_t there = mock_hw.pwm_duty;
    TEST_ASSERT_UINT32_WITHIN(1, curve_duty(150), there);
    mock_zb_off();
    mock_wait_ms(3000);

    TEST_ASSERT_EQUAL_INT64(t1 + STACK_STEP + OFF_FADE, mock_pin_ms(BEC, 0));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(there, mock_pwm_peak(t1, END), "it went up again before going out");
    assert_light_matches_stack();
    TEST_ASSERT_FALSE(mock_zb_light_on());
}

TEST_CASE("light: Stop in the middle of a fade holds the light where the stack stopped", "[app][light]")
{
    app_boot_lit(200);
    mock_zb_move_to_level(50, 30, true);
    mock_wait_ms(1000);
    const int64_t t1 = mock_now_ms();
    mock_zb_stop();
    mock_wait_ms(3000);

    TEST_ASSERT_EQUAL_UINT8(150, mock_zb_level());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(curve_duty(150), mock_pwm_lowest(t1, END), "it went on towards the old target");
    assert_light_matches_stack();
}

TEST_CASE("light: a new brightness while off leaves the light dark until it is switched on", "[app][light]")
{
    app_boot_paired(200);
    mock_zb_move_to_level(80, 0, false);
    mock_wait_ms(1000);
    TEST_ASSERT_EQUAL_INT64_MESSAGE(-1, mock_pin_ms(BEC, 1), "the BEC was switched on");
    TEST_ASSERT_EQUAL_UINT8(80, mock_zb_level());

    const int64_t t0 = mock_now_ms();
    mock_zb_on();
    mock_wait_ms(3000);
    TEST_ASSERT_EQUAL_UINT32(curve_duty(80), mock_pwm_peak(t0, END));
    assert_light_matches_stack();
}

TEST_CASE("light: a Step command is followed in the stack's steps", "[app][light]")
{
    app_boot_lit(100);
    const int before = steps_followed();
    const int64_t t0 = mock_now_ms();
    mock_zb_step(true, 50, 5);
    mock_wait_ms(3000);

    TEST_ASSERT_EQUAL(5, steps_followed() - before);
    TEST_ASSERT_EQUAL_UINT32(curve_duty(100), mock_pwm_lowest(t0, END));
    TEST_ASSERT_EQUAL_UINT32(curve_duty(150), mock_pwm_peak(t0, END));
    TEST_ASSERT_EQUAL_UINT32(curve_duty(150), mock_pwm_at_ms(t0 + 5 * STACK_STEP + STACK_STEP));
    assert_light_matches_stack();
}

TEST_CASE("light: a Step command with no transition time is one fade of 300 ms", "[app][light]")
{
    app_boot_lit(100);
    const int64_t t0 = mock_now_ms();
    mock_zb_step(true, 50, 0);
    mock_wait_ms(3000);

    TEST_ASSERT_LESS_THAN_UINT32(curve_duty(150), mock_pwm_at_ms(t0 + MIN_FADE - 10));
    TEST_ASSERT_EQUAL_UINT32(curve_duty(150), mock_pwm_at_ms(t0 + MIN_FADE));
    assert_light_matches_stack();

    mock_zb_step(false, 120, 0); /* and down */
    assert_light_matches_stack();
    TEST_ASSERT_EQUAL_UINT8(30, mock_zb_level());
}

TEST_CASE("light: two brightness changes a second apart", "[app][light]")
{
    app_boot_lit(200);
    mock_zb_move_to_level(50, 0, true);
    mock_wait_ms(1000);
    const int64_t t1 = mock_now_ms();
    mock_zb_move_to_level(120, 0, true);
    mock_wait_ms(3000);

    TEST_ASSERT_EQUAL_UINT32(curve_duty(120), mock_pwm_at_ms(t1 + MIN_FADE));
    TEST_ASSERT_EQUAL_UINT32(curve_duty(50), mock_pwm_lowest(t1, END));
    TEST_ASSERT_EQUAL_UINT32(curve_duty(120), mock_pwm_peak(t1, END));
    assert_light_matches_stack();
}

TEST_CASE("light: a second command 0.2 s after the first heads straight for the new target", "[app][light]")
{
    app_boot_lit(200);
    const int64_t t0 = mock_now_ms();
    mock_zb_move_to_level(50, 10, true);
    mock_wait_ms(200);
    const int64_t t1 = mock_now_ms();
    mock_zb_move_to_level(120, 10, true);
    mock_wait_ms(3000);

    TEST_ASSERT_EQUAL_UINT32(curve_duty(120), mock_pwm_at_ms(t1 + 1000));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(curve_duty(120), mock_pwm_lowest(t0, END), "it went below the new target first");
    assert_light_matches_stack();
}

TEST_CASE("light: brightness 0 over 1 s dims down and then switches off", "[app][light]")
{
    app_boot_lit(200);
    const int64_t t0 = mock_now_ms();
    mock_zb_move_to_level(0, 10, true);
    mock_wait_ms(3000);

    TEST_ASSERT_UINT32_WITHIN(1, curve_duty(100.5), mock_pwm_at_ms(t0 + 500));
    TEST_ASSERT_UINT32_WITHIN(1, curve_duty(200 - 199 * 0.99), mock_pwm_at_ms(t0 + 990)); /* all but dark */
    TEST_ASSERT_EQUAL_INT64(t0 + 1000 + OFF_FADE, mock_pin_ms(BEC, 0));
    TEST_ASSERT_FALSE(mock_zb_light_on());
    assert_light_matches_stack();

    /* The stack is left at brightness 0. Switched on like that, the light is on at its
     * lowest brightness: "on" in Home Assistant must never be a dark strip. */
    mock_zb_on();
    assert_light_matches_stack();
    TEST_ASSERT_EQUAL_UINT32(curve_duty(1), mock_hw.pwm_duty);
    TEST_ASSERT_EQUAL(1, mock_hw.pin_level[BEC]);
}

TEST_CASE("light: a Step long after a brightness command is followed", "[app][light]")
{
    app_boot_lit(200);
    mock_zb_move_to_level(50, 0, true);
    mock_wait_ms(10 * 1000);
    mock_zb_step(true, 40, 0);
    assert_light_matches_stack();
    TEST_ASSERT_EQUAL_UINT32(curve_duty(90), mock_hw.pwm_duty);
}

TEST_CASE("light: off, on, off, on ends on, at the brightness from before", "[app][light]")
{
    app_boot_lit(200);
    mock_zb_off();
    mock_wait_ms(2000);
    mock_zb_on();
    mock_wait_ms(2000);
    mock_zb_off();
    mock_wait_ms(2000);
    TEST_ASSERT_EQUAL_UINT32(0, mock_hw.pwm_duty);
    mock_zb_on();
    assert_light_matches_stack();
    TEST_ASSERT_EQUAL_UINT32(curve_duty(200), mock_hw.pwm_duty);
}

TEST_CASE("light: on and off again within the on-fade", "[app][light]")
{
    app_boot_paired(200);
    mock_zb_on();
    mock_wait_ms(300); /* the light is on its way up */
    const int64_t  t1    = mock_now_ms();
    const uint32_t there = mock_hw.pwm_duty;
    TEST_ASSERT_GREATER_THAN_UINT32(0, there);
    mock_zb_off();
    mock_wait_ms(3000);

    TEST_ASSERT_EQUAL_UINT32_MESSAGE(mock_pwm_at_ms(t1 + STACK_STEP), mock_pwm_peak(t1 + STACK_STEP, END),
                                     "it kept rising after the off had arrived");
    TEST_ASSERT_LESS_THAN_UINT32(curve_duty(200), mock_pwm_peak(t1, END));
    assert_light_matches_stack();
    TEST_ASSERT_EQUAL_UINT32(0, mock_hw.pwm_duty);
}

TEST_CASE("light: a Step down over 1 s dims in the stack's steps", "[app][light]")
{
    app_boot_lit(200);
    const int64_t t0 = mock_now_ms();
    mock_zb_step(false, 100, 10);
    assert_light_matches_stack();
    TEST_ASSERT_EQUAL_UINT32(curve_duty(100), mock_hw.pwm_duty);
    TEST_ASSERT_EQUAL_UINT32(curve_duty(200), mock_pwm_peak(t0, END));
}
