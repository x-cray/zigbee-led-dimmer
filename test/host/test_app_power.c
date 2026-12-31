/*
 * Battery reports, the low-voltage cut-off from end to end, the factory reset, and what
 * keeps the board reachable over USB: the whole firmware on the mocked chip.
 */
#include "app.h"

#define MONITOR_MS  (APP_UP_MS + 5000) /* the battery monitor's first reading */
#define ASK_MS      50                 /* without a USB host a reading takes this long: see test_battery.c */
#define READ_OFF_MS (CONFIG_BATT_INTERVAL_OFF_S * 1000 + ASK_MS)
#define READ_ON_MS  (CONFIG_BATT_INTERVAL_ON_S * 1000 + ASK_MS)
#define HOUR_MS     (60 * MINUTE_MS)

/* ---- Battery reports ----------------------------------------------------- */

TEST_CASE("battery report: voltage and percentage go out with the first reading", "[app][battery]")
{
    app_boot_paired(200);
    mock_wait_until_ms(MONITOR_MS + ASK_MS);

    TEST_ASSERT_EQUAL(1, mock_zb_reports(ATTR_BATTERY_VOLTAGE));
    TEST_ASSERT_EQUAL(1, mock_zb_reports(ATTR_BATTERY_PERCENT));
    TEST_ASSERT_EQUAL(239, mock_zb_last_report(ATTR_BATTERY_VOLTAGE)); /* in 0.1 V */
    TEST_ASSERT_EQUAL(156, mock_zb_last_report(ATTR_BATTERY_PERCENT)); /* in 0.5 % */
    /* The library makes the voltage read-only and then refuses to report it. */
    TEST_ASSERT_FALSE(mock_log_has("could not be made reportable"));
    TEST_ASSERT_FALSE(mock_log_has("Report 0x"));
}

TEST_CASE("battery report: a steady pack is reported again every half hour only", "[app][battery]")
{
    app_boot_paired(200);
    mock_wait_until_ms(MONITOR_MS + CONFIG_BATT_REPORT_MAX_S * 1000);
    TEST_ASSERT_EQUAL(1, mock_zb_reports(ATTR_BATTERY_VOLTAGE));

    mock_wait_ms(2 * READ_OFF_MS);
    TEST_ASSERT_EQUAL(2, mock_zb_reports(ATTR_BATTERY_VOLTAGE));
    TEST_ASSERT_EQUAL(2, mock_zb_reports(ATTR_BATTERY_PERCENT));

    mock_wait_until_ms(MONITOR_MS + 4 * HOUR_MS);
    TEST_ASSERT_INT_WITHIN(1, 8, mock_zb_reports(ATTR_BATTERY_VOLTAGE));
}

TEST_CASE("battery report: a change of 0.2 V is reported at the next reading, 0.1 V is not", "[app][battery]")
{
    app_boot_paired(200);
    mock_wait_until_ms(MONITOR_MS + ASK_MS);

    mock_hw.pack_mv = 23900;
    mock_wait_ms(READ_OFF_MS);
    TEST_ASSERT_EQUAL(1, mock_zb_reports(ATTR_BATTERY_VOLTAGE));
    TEST_ASSERT_EQUAL_MESSAGE(238, mock_zb_attr(ATTR_BATTERY_VOLTAGE), "the attribute follows every reading");

    mock_hw.pack_mv = 23800;
    mock_wait_ms(READ_OFF_MS);
    TEST_ASSERT_EQUAL(2, mock_zb_reports(ATTR_BATTERY_VOLTAGE));
    TEST_ASSERT_EQUAL(237, mock_zb_last_report(ATTR_BATTERY_VOLTAGE));
}

TEST_CASE("battery report: nothing is sent while off the network; the first reading after joining goes out", "[app][battery]")
{
    mock_hw.pack_mv  = 24000;
    mock_zb.in_range = false;
    app_boot();
    mock_wait_ms(5 * MINUTE_MS);
    TEST_ASSERT_EQUAL(0, mock_zb_reports(ATTR_BATTERY_VOLTAGE));
    TEST_ASSERT_EQUAL(0, mock_zb_reports_off_network);
    TEST_ASSERT_EQUAL(239, mock_zb_attr(ATTR_BATTERY_VOLTAGE));

    mock_zb.in_range = true;
    mock_wait_ms(7 * MINUTE_MS);
    TEST_ASSERT_TRUE(mock_zb.joined);
    TEST_ASSERT_EQUAL(1, mock_zb_reports(ATTR_BATTERY_VOLTAGE));
}

TEST_CASE("battery report: with no pack the percentage is 'unknown'", "[app][battery]")
{
    mock_zb.stored_network = true; /* nothing on the battery pin: the board on USB or a bench supply */
    app_boot();
    mock_wait_until_ms(MONITOR_MS + ASK_MS);
    TEST_ASSERT_EQUAL(0, mock_zb_last_report(ATTR_BATTERY_VOLTAGE));
    TEST_ASSERT_EQUAL(0xFF, mock_zb_last_report(ATTR_BATTERY_PERCENT));
}

/* ---- The cut-off --------------------------------------------------------- */

static void assert_cut_off_sleep(void)
{
    TEST_ASSERT_EQUAL(MOCK_DEEP_SLEEP, mock_state());
    TEST_ASSERT_EQUAL_UINT64(CONFIG_BATT_CUTOFF_RECHECK_MIN * 60ULL * 1000000, mock_hw.sleep_timer_us);
    TEST_ASSERT_EQUAL(0, mock_hw.pin_level[BEC]);
    TEST_ASSERT_EQUAL(0, mock_hw.pin_level[PWM]);
    TEST_ASSERT_TRUE_MESSAGE(mock_hw.pin_hold[BEC], "the BEC gate is not held low through deep sleep");
    TEST_ASSERT_TRUE_MESSAGE(mock_hw.pin_hold[PWM], "the PWM gate is not held low through deep sleep");
}

TEST_CASE("cut-off: a lit strip on an empty pack fades out, says so, and the chip sleeps", "[app][battery][cut-off]")
{
    app_boot_lit(200);
    const int64_t t0 = mock_now_ms();
    mock_hw.pack_mv  = 19000;
    mock_wait_ms(MINUTE_MS);

    const int64_t cut = mock_log_ms("Battery cut-off at 18997 mV: switching off");
    TEST_ASSERT_NOT_EQUAL(-1, cut);
    TEST_ASSERT_LESS_OR_EQUAL_INT64_MESSAGE(t0 + 3 * READ_ON_MS, cut, "three readings 10 s apart are enough");
    TEST_ASSERT_GREATER_THAN_INT64_MESSAGE(t0 + READ_ON_MS, cut, "a single low reading is not");

    /* a slow fade-out of 2 s, from where the light was */
    TEST_ASSERT_EQUAL_UINT32(curve_duty(200), mock_pwm_at_ms(cut));
    TEST_ASSERT_UINT32_WITHIN(1, curve_duty(100), mock_pwm_at_ms(cut + 1000));
    TEST_ASSERT_EQUAL_INT64(cut + 2000, mock_pin_ms(BEC, 0));
    TEST_ASSERT_EQUAL_UINT32(curve_duty(200), mock_pwm_peak(cut, mock_now_ms()));

    /* Home Assistant is told: off, battery 0 % */
    TEST_ASSERT_FALSE(mock_zb_light_on());
    TEST_ASSERT_EQUAL(0, mock_zb_last_report(ATTR_ON_OFF));
    TEST_ASSERT_EQUAL(0, mock_zb_last_report(ATTR_BATTERY_PERCENT));

    /* and a second for the reports to go out, before the radio is off for good */
    assert_cut_off_sleep();
    TEST_ASSERT_INT64_WITHIN(150, cut + 2000 + 1000, mock_now_ms());
}

TEST_CASE("cut-off: with the light off it takes three readings a minute apart", "[app][battery][cut-off]")
{
    app_boot_paired(200);
    mock_wait_until_ms(MONITOR_MS + ASK_MS);
    mock_hw.pack_mv = 19000;
    mock_wait_ms(2 * READ_OFF_MS);
    TEST_ASSERT_EQUAL(MOCK_RUNNING, mock_state());
    mock_wait_ms(READ_OFF_MS + 2000);

    assert_cut_off_sleep();
    TEST_ASSERT_EQUAL_INT64_MESSAGE(-1, mock_pin_ms(BEC, 1), "the BEC was switched on");
    TEST_ASSERT_EQUAL(0, mock_zb_last_report(ATTR_BATTERY_PERCENT));
}

TEST_CASE("cut-off: a pack that sags under load and recovers is left alone", "[app][battery][cut-off]")
{
    app_boot_lit(254);
    for (int i = 0; i < 20; i++) {
        mock_hw.pack_mv = 19000; /* two low readings ... */
        mock_wait_ms(2 * READ_ON_MS);
        mock_hw.pack_mv = 20000; /* ... and one above the cut-off */
        mock_wait_ms(READ_ON_MS);
    }
    TEST_ASSERT_EQUAL(MOCK_RUNNING, mock_state());
    TEST_ASSERT_EQUAL_UINT32(CONFIG_DIMMER_MAX_DUTY, mock_hw.pwm_duty);
}

TEST_CASE("cut-off: an empty pack at power-up never gets as far as the radio or the BEC", "[app][battery][cut-off]")
{
    mock_hw.pack_mv        = 18000;
    mock_zb.stored_network = true;
    app_boot();

    assert_cut_off_sleep();
    TEST_ASSERT_FALSE(mock_zb.started);
    TEST_ASSERT_FALSE(mock_task_exists("Zigbee_main"));
    TEST_ASSERT_EQUAL_INT64(-1, mock_pin_ms(BEC, 1));
    TEST_ASSERT_EQUAL(0, mock_hw.nvs_inits);
}

TEST_CASE("cut-off: WATCH OUT, with a USB host connected an empty pack is not protected", "[app][battery][cut-off][usb]")
{
    /* The owner's choice: USB is only connected for short sessions at the bench. The pack
     * has no BMS, so nothing else stops a lit strip from draining it. */
    mock_usb_host(0, MOCK_NEVER);
    app_boot_lit(200);
    mock_hw.pack_mv = 19000;
    mock_wait_ms(30 * MINUTE_MS);

    TEST_ASSERT_EQUAL(MOCK_RUNNING, mock_state());
    TEST_ASSERT_EQUAL_UINT32(curve_duty(200), mock_hw.pwm_duty);
    TEST_ASSERT_FALSE(mock_log_has("Battery cut-off"));
    TEST_ASSERT_GREATER_THAN(100, mock_log_count("below cut-off, ignored: USB host connected"));

    /* Unplugged, the cut-off is back within three readings. */
    mock_usb_host(0, mock_now_ms());
    mock_wait_ms(MINUTE_MS);
    assert_cut_off_sleep();
}

/* ---- Staying reachable over USB ------------------------------------------ */

TEST_CASE("usb: the bare board on a computer runs for a day with no sleep and no restart", "[app][usb][sleep]")
{
    /* Nothing on the battery pin: it floats, and reads like an empty pack now and then. */
    mock_hw.float_lo_mv = 2500;
    mock_hw.float_hi_mv = 7400;
    mock_usb_host(0, MOCK_NEVER);
    app_boot();
    mock_wait_ms(24 * HOUR_MS);

    TEST_ASSERT_EQUAL(MOCK_RUNNING, mock_state());
    TEST_ASSERT_TRUE(mock_zb.joined);
    TEST_ASSERT_FALSE_MESSAGE(mock_hw.could_light_sleep, "one light sleep kills the USB port until the next reset");
    TEST_ASSERT_GREATER_THAN(0, mock_log_count("below cut-off, ignored: USB host connected"));
}

TEST_CASE("usb: with a host, light sleep stays off through light on and off", "[app][usb][sleep]")
{
    mock_usb_host(0, MOCK_NEVER);
    app_boot_paired(200);
    for (int i = 0; i < 5; i++) {
        mock_zb_on();
        mock_wait_ms(MINUTE_MS);
        mock_zb_off();
        mock_wait_ms(MINUTE_MS);
    }
    TEST_ASSERT_FALSE(mock_hw.could_light_sleep);
    TEST_ASSERT_EQUAL(MOCK_RUNNING, mock_state());
}

TEST_CASE("usb: an empty pack at power-up with a host that enumerates after 2 s still boots", "[app][usb][cut-off]")
{
    mock_hw.pack_mv        = 18000;
    mock_zb.stored_network = true;
    mock_usb_host(2000, MOCK_NEVER);
    app_boot();
    mock_wait_ms(HOUR_MS);

    TEST_ASSERT_EQUAL(MOCK_RUNNING, mock_state());
    TEST_ASSERT_TRUE(mock_zb.joined);
    TEST_ASSERT_FALSE(mock_hw.could_light_sleep);
    TEST_ASSERT_TRUE(mock_log_has("Pack below cut-off, but a USB host is connected: cut-off skipped"));
}

TEST_CASE("sleep: on the pack alone, light sleep is allowed while dark and held off while lit", "[app][sleep]")
{
    app_boot_paired(200);
    TEST_ASSERT_FALSE_MESSAGE(light_sleep_possible(), "the first 5 s are for a USB host to show up");
    mock_wait_until_ms(APP_UP_MS + 5000 + 10);
    TEST_ASSERT_TRUE(light_sleep_possible());

    mock_zb_on();
    mock_wait_ms(STACK_STEP + 10);
    TEST_ASSERT_FALSE_MESSAGE(light_sleep_possible(), "the PWM stops in light sleep");
    mock_wait_ms(MINUTE_MS);
    TEST_ASSERT_FALSE(light_sleep_possible());

    mock_zb_off();
    mock_wait_ms(STACK_STEP + OFF_FADE + 10);
    TEST_ASSERT_TRUE(light_sleep_possible());
}

/* ---- Factory reset ------------------------------------------------------- */

TEST_CASE("factory reset: BOOT held for 3 s after power-up forgets the network", "[app][factory-reset]")
{
    mock_hw.pack_mv        = 24000;
    mock_zb.stored_network = true;
    mock_hw.boot_from_ms   = MOCK_BOOT_MS + 500;
    mock_hw.boot_until_ms  = MOCK_NEVER;
    app_boot();
    mock_wait_ms(10 * 1000);

    TEST_ASSERT_EQUAL(1, mock_hw.nvs_erases);
    TEST_ASSERT_TRUE(mock_log_has("Factory reset: erasing Zigbee network data"));
    TEST_ASSERT_TRUE(mock_log_has("Factory new: searching for a network to join"));
    TEST_ASSERT_TRUE(mock_zb.joined);
}

TEST_CASE("factory reset: without the button, and with a short press, the pairing is kept", "[app][factory-reset]")
{
    mock_hw.boot_from_ms  = MOCK_BOOT_MS + 500;
    mock_hw.boot_until_ms = MOCK_BOOT_MS + 1500;
    app_boot_paired(200);

    TEST_ASSERT_EQUAL(0, mock_hw.nvs_erases);
    TEST_ASSERT_EQUAL(1, mock_hw.nvs_inits);
    TEST_ASSERT_FALSE(mock_log_has("Factory new"));
}
