/*
 * Getting onto the network and staying there: the whole firmware against the mock of the
 * Zigbee library. The network identifiers in here are made up.
 */
#include "app.h"

#define ED_TIMEOUT_MS  (64 * MINUTE_MS)
#define POLL_OFF       CONFIG_ZB_POLL_OFF_MS
#define POLL_ON        CONFIG_ZB_POLL_ON_MS
#define ANSWER_MARGIN  500 /* ms after the next poll was due, the parent counts as answering again */

/* The waits between tries to get onto the network: doubling from 1 s, up to 5 minutes. */
static const int WAITS_S[] = {1, 2, 4, 8, 16, 32, 64, 128, 256, 300, 300, 300};
#define WAITS ((int)(sizeof(WAITS_S) / sizeof(WAITS_S[0])))

/* When the nth search for an open network (or the nth rejoin) was started */
static int64_t try_ms(bool search, int nth)
{
    for (int i = 0; i < mock_zb_tries(); i++) {
        if (mock_zb_try_is_search(i) == search && nth-- == 0) {
            return mock_zb_try_ms(i);
        }
    }
    TEST_FAIL_MESSAGE("fewer tries to get onto the network than expected");
    return 0;
}

static int tries(bool search)
{
    int count = 0;
    for (int i = 0; i < mock_zb_tries(); i++) {
        count += mock_zb_try_is_search(i) == search;
    }
    return count;
}

#define SEARCH true
#define REJOIN false

/* ---- Joining ------------------------------------------------------------- */

TEST_CASE("network: a new device searches for an open network and joins it", "[app][network]")
{
    mock_hw.pack_mv = 24000;
    app_boot();
    TEST_ASSERT_EQUAL_INT64(APP_UP_MS, mock_now_ms());
    mock_wait_ms(5000);

    TEST_ASSERT_TRUE(mock_zb.joined);
    TEST_ASSERT_EQUAL(1, tries(SEARCH));
    TEST_ASSERT_TRUE(mock_log_has("Factory new: searching for a network to join"));
    TEST_ASSERT_EQUAL_INT64(APP_UP_MS + MOCK_ZB_FIRST_START_MS + MOCK_ZB_SEARCH_MS + MOCK_ZB_JOIN_MS,
                            mock_log_ms("Joined network"));
    TEST_ASSERT_TRUE(mock_log_has("Parent 0x0000: link quality 255 from its beacon, RSSI not measured yet"));
    TEST_ASSERT_TRUE(mock_log_has("On network: PAN 0x1a2b, channel 15, short 0x3c4d"));

    /* It tells the coordinator that the light is off, */
    TEST_ASSERT_EQUAL(1, mock_zb_reports(ATTR_ON_OFF));
    TEST_ASSERT_EQUAL(0, mock_zb_last_report(ATTR_ON_OFF));
    /* and the light is dark and ready. */
    TEST_ASSERT_EQUAL(0, mock_hw.pin_level[BEC]);
    TEST_ASSERT_EQUAL_UINT8(254, mock_zb_level());
}

TEST_CASE("network: how the device presents itself", "[app][network]")
{
    mock_hw.pack_mv = 24000;
    app_boot();
    mock_wait_ms(5000);

    TEST_ASSERT_TRUE(mock_zb.device_registered);
    TEST_ASSERT_EQUAL_STRING("DIY", mock_zb.manufacturer);
    TEST_ASSERT_EQUAL_STRING("zb-led-dimmer", mock_zb.model);
    TEST_ASSERT_FALSE_MESSAGE(mock_zb.rx_on_when_idle, "a sleepy end device keeps its radio off between polls");
    TEST_ASSERT_EQUAL_UINT32(ED_TIMEOUT_MS, mock_zb.ed_timeout_ms);
    TEST_ASSERT_EQUAL_HEX32(CONFIG_ZB_CHANNEL_MASK, mock_zb.channels);
    TEST_ASSERT_EQUAL_UINT32(POLL_OFF, mock_zb.keepalive_ms);
    /* light, brightness and battery */
    TEST_ASSERT_EQUAL(0, mock_zb_attr(ATTR_ON_OFF));
    TEST_ASSERT_EQUAL(254, mock_zb_attr(ATTR_LEVEL));
    TEST_ASSERT_NOT_EQUAL(-1, mock_zb_attr(ATTR_BATTERY_VOLTAGE));
    TEST_ASSERT_NOT_EQUAL(-1, mock_zb_attr(ATTR_BATTERY_PERCENT));
}

TEST_CASE("network: joins through a device heard at link quality 0", "[app][network]")
{
    /* The library's own limit is 75, which the coordinator at the owner's desk never
     * reached. The firmware sets its own: CONFIG_ZB_MIN_JOIN_LQI. */
    mock_hw.pack_mv    = 24000;
    mock_zb.beacon_lqi = CONFIG_ZB_MIN_JOIN_LQI;
    app_boot();
    mock_wait_ms(5000);
    TEST_ASSERT_EQUAL_UINT8(CONFIG_ZB_MIN_JOIN_LQI, mock_zb.min_join_lqi);
    TEST_ASSERT_TRUE(mock_zb.joined);
}

TEST_CASE("network: with no network to join, the searches come at growing waits", "[app][network]")
{
    mock_hw.pack_mv  = 24000;
    mock_zb.in_range = false;
    app_boot();
    mock_wait_ms(30 * MINUTE_MS);

    TEST_ASSERT_FALSE(mock_zb.joined);
    for (int i = 0; i < WAITS; i++) {
        TEST_ASSERT_EQUAL_INT64(MOCK_ZB_SEARCH_MS + WAITS_S[i] * 1000, try_ms(SEARCH, i + 1) - try_ms(SEARCH, i));
    }
    TEST_ASSERT_TRUE(mock_log_has("No network to join (0x03), next try in 1 s"));
    TEST_ASSERT_TRUE(mock_log_has("No network to join (0x03), next try in 300 s"));
    TEST_ASSERT_EQUAL(0, mock_zb_reports_off_network);

    /* The network opens: the next search finds it. */
    mock_zb.in_range = true;
    mock_wait_ms(6 * MINUTE_MS);
    TEST_ASSERT_TRUE(mock_zb.joined);
}

TEST_CASE("network: a network that is closed to new devices is not joined", "[app][network]")
{
    mock_hw.pack_mv     = 24000;
    mock_zb.permit_join = false;
    app_boot();
    mock_wait_ms(MINUTE_MS);
    TEST_ASSERT_FALSE(mock_zb.joined);
    TEST_ASSERT_GREATER_THAN(3, tries(SEARCH));

    mock_zb.permit_join = true; /* "Add device" in Home Assistant */
    mock_wait_ms(MINUTE_MS);
    TEST_ASSERT_TRUE(mock_zb.joined);
}

TEST_CASE("network: a join attempt that is given up part-way is tried again after 5 s", "[app][network]")
{
    mock_hw.pack_mv  = 24000;
    mock_zb.in_range = false;
    app_boot();
    mock_wait_ms(1000);
    const int     before = tries(SEARCH);
    const int64_t t0     = mock_now_ms();
    mock_zb_leave(false); /* the library raises "leave" for it */
    mock_wait_ms(6000);

    TEST_ASSERT_TRUE(mock_log_has("Join attempt did not complete; will try again"));
    TEST_ASSERT_EQUAL_INT64(t0 + 5000, try_ms(SEARCH, before));
}

/* ---- After a reset ------------------------------------------------------- */

TEST_CASE("network: a paired device is back on its network 0.4 s after the stack starts", "[app][network]")
{
    mock_zb.permit_join = false; /* a rejoin needs no open network */
    app_boot_paired(200);

    TEST_ASSERT_EQUAL_INT64(APP_UP_MS + MOCK_ZB_REJOIN_OK_MS, mock_log_ms("On network:"));
    TEST_ASSERT_EQUAL(0, tries(SEARCH));
    TEST_ASSERT_EQUAL(0, mock_zb_last_report(ATTR_ON_OFF)); /* after a reset the light is off, and says so */
}

TEST_CASE("network: rejoins over a link of quality 0", "[app][network]")
{
    /* Seen on the board: the coordinator at -80 dBm reads as link quality 0. */
    mock_zb.beacon_lqi = 0;
    app_boot_paired(200);
    TEST_ASSERT_TRUE(mock_log_has("Parent 0x0000: link quality 0 from its beacon"));
}

TEST_CASE("network: out of reach after a reset, the rejoin tries come at growing waits", "[app][network]")
{
    mock_hw.pack_mv        = 24000;
    mock_zb.stored_network = true;
    mock_zb.in_range       = false;
    app_boot();
    mock_wait_ms(40 * MINUTE_MS);

    TEST_ASSERT_FALSE(mock_zb.joined);
    for (int i = 0; i < WAITS; i++) {
        TEST_ASSERT_EQUAL_INT64(MOCK_ZB_REJOIN_FAIL_MS + WAITS_S[i] * 1000, try_ms(REJOIN, i + 1) - try_ms(REJOIN, i));
    }
    TEST_ASSERT_TRUE(mock_log_has("BDB Device Reboot failed (0x03), next try in 1 s"));
    TEST_ASSERT_EQUAL_MESSAGE(0, tries(SEARCH), "it looked for another network: that would need a new pairing");
    TEST_ASSERT_TRUE(mock_zb.stored_network);
    TEST_ASSERT_EQUAL(0, mock_hw.nvs_erases);

    /* Back in reach: on the network at the next try, however long it was away. */
    mock_zb.in_range = true;
    mock_wait_ms(6 * MINUTE_MS);
    TEST_ASSERT_TRUE(mock_zb.joined);
    TEST_ASSERT_EQUAL(0, tries(SEARCH));
}

TEST_CASE("network: the waits start from 1 s again once the device has been on a network", "[app][network]")
{
    mock_hw.pack_mv        = 24000;
    mock_zb.stored_network = true;
    mock_zb.in_range       = false;
    app_boot();
    mock_wait_ms(2 * MINUTE_MS); /* several failed tries */
    mock_zb.in_range = true;
    mock_wait_ms(2 * MINUTE_MS);
    TEST_ASSERT_TRUE(mock_zb.joined);

    mock_zb.in_range = false;
    mock_log_clear();
    mock_zb_leave(true);
    mock_wait_ms(1000 + MOCK_ZB_REJOIN_FAIL_MS + 100);
    TEST_ASSERT_TRUE(mock_log_has("failed (0x03), next try in 1 s"));
}

TEST_CASE("network: a try that the library refuses to start is tried again, with the same waits", "[app][network]")
{
    mock_hw.pack_mv        = 24000;
    mock_zb.stored_network = true;
    mock_zb.in_range       = false;
    app_boot();
    mock_wait_until_ms(APP_UP_MS + MOCK_ZB_REJOIN_FAIL_MS + 500); /* the first try has failed */
    mock_zb.refuse_commissioning = true;
    mock_wait_ms(4000); /* the tries due after 1 s and after another 2 s are refused */
    TEST_ASSERT_EQUAL(2, mock_log_count("Commissioning did not start"));
    TEST_ASSERT_TRUE(mock_log_has("next try in 4 s"));

    mock_zb.refuse_commissioning = false;
    mock_zb.in_range             = true;
    mock_wait_ms(5000);
    TEST_ASSERT_TRUE(mock_zb.joined);
}

/* ---- The list of devices in range ---------------------------------------- */

TEST_CASE("network: after a failed round with 8 s or more to the next, the devices in range are listed", "[app][network][scan]")
{
    mock_hw.pack_mv        = 24000;
    mock_zb.stored_network = true;
    mock_zb.in_range       = false;
    mock_zb_beacon(0x1a2b, 15, 0x0000, -80, 0, false);
    mock_zb_beacon(0x5e6f, 25, 0x7a8b, -52, 180, true);
    app_boot();

    /* Rounds 1 to 3 are followed by waits of 1, 2 and 4 s: too short for a scan. */
    const int64_t round4_fails = APP_UP_MS + 4 * MOCK_ZB_REJOIN_FAIL_MS + (1 + 2 + 4) * 1000;
    mock_wait_until_ms(round4_fails);
    TEST_ASSERT_EQUAL(0, mock_zb.scans);

    mock_wait_ms(500 + MOCK_ZB_SCAN_MS + 100);
    TEST_ASSERT_EQUAL(1, mock_zb.scans);
    TEST_ASSERT_EQUAL_INT64(round4_fails + 500, mock_log_ms("Scanning for Zigbee devices in range"));
    TEST_ASSERT_TRUE(mock_log_has("  PAN 0x1a2b, channel 15, from 0x0000: RSSI -80 dBm, link quality 0, joining closed"));
    TEST_ASSERT_TRUE(mock_log_has("  PAN 0x5e6f, channel 25, from 0x7a8b: RSSI -52 dBm, link quality 180, joining open"));
    TEST_ASSERT_TRUE(mock_log_has("Scan done: 2 heard, 1 with joining open (link quality needed to join: 0)"));

    /* One list after every later round (at 30 minutes the last round is over, and its
     * list too), and none of them in the way of a try. */
    mock_wait_until_ms(30 * MINUTE_MS);
    TEST_ASSERT_EQUAL(tries(REJOIN) - 3, mock_zb.scans);
    TEST_ASSERT_EQUAL_MESSAGE(0, mock_zb.scans_cut_short, "a try to rejoin started while the scan for the log was running");
}

TEST_CASE("network: the list says so when nothing at all is heard", "[app][network][scan]")
{
    mock_hw.pack_mv  = 24000;
    mock_zb.in_range = false;
    app_boot();
    mock_wait_ms(MINUTE_MS);
    TEST_ASSERT_GREATER_THAN(0, mock_zb.scans);
    TEST_ASSERT_TRUE(mock_log_has("Scan done: no Zigbee device heard on any channel"));
}

TEST_CASE("network: no list once the device is on the network", "[app][network][scan]")
{
    app_boot_paired(200);
    mock_wait_ms(10 * MINUTE_MS);
    TEST_ASSERT_EQUAL(0, mock_zb.scans);
}

/* ---- Leaving ------------------------------------------------------------- */

TEST_CASE("network: removed from the network, it looks for one to join, and a lit light stays lit", "[app][network]")
{
    app_boot_lit(200);
    const int64_t t0 = mock_now_ms();
    mock_zb_leave(false); /* "Remove device" in Home Assistant */
    TEST_ASSERT_FALSE(mock_zb.joined);
    mock_wait_ms(10 * 1000);

    TEST_ASSERT_TRUE(mock_log_has("Left the network; will look for one to join"));
    TEST_ASSERT_EQUAL_INT64(t0 + 2000, try_ms(SEARCH, 0));
    TEST_ASSERT_TRUE(mock_zb.joined);
    TEST_ASSERT_EQUAL_UINT32(curve_duty(200), mock_pwm_lowest(t0, mock_now_ms()));

    /* On the new network it reports the state the light is really in. */
    TEST_ASSERT_EQUAL(1, mock_zb_last_report(ATTR_ON_OFF));
    TEST_ASSERT_TRUE(mock_zb_light_on());
    TEST_ASSERT_EQUAL_UINT32(POLL_ON, mock_zb.keepalive_ms);
    mock_zb_off();
    assert_light_matches_stack();
}

TEST_CASE("network: told by its parent to rejoin, it does, without a search", "[app][network]")
{
    app_boot_paired(200);
    mock_zb.permit_join = false;
    const int64_t t0    = mock_now_ms();
    const int     before = tries(REJOIN);
    mock_zb_leave(true);
    mock_wait_ms(3000);

    TEST_ASSERT_TRUE(mock_log_has("Told to rejoin the network"));
    TEST_ASSERT_EQUAL_INT64(t0 + 1000, try_ms(REJOIN, before));
    TEST_ASSERT_EQUAL(0, tries(SEARCH));
    TEST_ASSERT_TRUE(mock_zb.joined);
    TEST_ASSERT_EQUAL(2, mock_log_count("On network:"));
}

/* ---- Polling ------------------------------------------------------------- */

TEST_CASE("network: polls every 3 s while dark and every 250 ms while lit", "[app][network][sleep]")
{
    app_boot_paired(200);
    TEST_ASSERT_EQUAL_UINT32(POLL_OFF, mock_zb.keepalive_ms);

    mock_zb_on();
    mock_wait_ms(STACK_STEP + 10);
    TEST_ASSERT_EQUAL_UINT32(POLL_ON, mock_zb.keepalive_ms);
    mock_wait_ms(5000);
    TEST_ASSERT_EQUAL_UINT32(POLL_ON, mock_zb.keepalive_ms);

    mock_zb_off();
    mock_wait_ms(STACK_STEP + OFF_FADE - 10);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(POLL_ON, mock_zb.keepalive_ms, "slow polls before the light is out");
    mock_wait_ms(20);
    TEST_ASSERT_EQUAL_UINT32(POLL_OFF, mock_zb.keepalive_ms);
}

/* ---- A parent that stops answering --------------------------------------- */

TEST_CASE("parent: three missed polls while dark are logged when it answers again", "[app][network][parent]")
{
    app_boot_paired(200);
    const int64_t poll = APP_UP_MS + MOCK_ZB_REJOIN_OK_MS + POLL_OFF; /* the first poll after the join */

    mock_wait_until_ms(poll + 100);
    mock_zb.parent_answers = false;
    mock_wait_until_ms(poll + 3 * POLL_OFF + 100);
    mock_zb.parent_answers = true;
    TEST_ASSERT_EQUAL(3, mock_zb.polls_failed);
    TEST_ASSERT_EQUAL_INT64(poll + POLL_OFF, mock_log_ms("Parent does not answer"));

    const int64_t last = poll + 3 * POLL_OFF;
    mock_wait_until_ms(last + POLL_OFF + ANSWER_MARGIN - 1);
    TEST_ASSERT_FALSE_MESSAGE(mock_log_has("Parent answers again"), "said before the next poll could have failed");
    mock_wait_ms(1);
    TEST_ASSERT_TRUE(mock_log_has("Parent answers again (failures: 3, over 6.0 s)"));

    mock_wait_ms(10 * MINUTE_MS);
    TEST_ASSERT_EQUAL(1, mock_log_count("Parent does not answer"));
    TEST_ASSERT_EQUAL(1, mock_log_count("Parent answers again"));
    TEST_ASSERT_EQUAL(MOCK_RUNNING, mock_state());
}

TEST_CASE("parent: 83 missed polls while lit", "[app][network][parent]")
{
    app_boot_lit(200);
    mock_zb.parent_answers = false;
    while (mock_zb.polls_failed < 83) {
        mock_wait_ms(10);
    }
    mock_zb.parent_answers = true;
    const int64_t last     = mock_zb.last_failed_poll_ms;
    mock_wait_ms(5000);

    TEST_ASSERT_EQUAL(83, mock_zb.polls_failed);
    TEST_ASSERT_TRUE(mock_log_has("Parent answers again (failures: 83, over 20.5 s)"));
    TEST_ASSERT_EQUAL_INT64(last + POLL_ON + ANSWER_MARGIN, mock_log_ms("Parent answers again"));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(curve_duty(200), mock_hw.pwm_duty, "the light changed");
}

TEST_CASE("parent: a single missed poll", "[app][network][parent]")
{
    app_boot_paired(200);
    mock_zb.parent_answers = false;
    while (mock_zb.polls_failed < 1) {
        mock_wait_ms(10);
    }
    mock_zb.parent_answers = true;
    mock_wait_ms(5000);
    TEST_ASSERT_TRUE(mock_log_has("Parent answers again (failures: 1, over 0.0 s)"));
    TEST_ASSERT_EQUAL_INT64(mock_zb.last_failed_poll_ms + POLL_OFF + ANSWER_MARGIN, mock_log_ms("Parent answers again"));
}

TEST_CASE("parent: the length of an outage is rounded to a tenth of a second, not cut off", "[app][network][parent]")
{
    /* As on the board: three polls a fraction of a millisecond less than 3 s apart. */
    app_boot_paired(200);
    mock_zb.poll_early_us  = 250;
    mock_zb.parent_answers = false;
    while (mock_zb.polls_failed < 3) {
        mock_wait_ms(10);
    }
    mock_zb.parent_answers = true;
    mock_wait_ms(5000);
    TEST_ASSERT_TRUE(mock_log_has("Parent answers again (failures: 3, over 6.0 s)"));
}

TEST_CASE("parent: two outages are counted apart", "[app][network][parent]")
{
    app_boot_lit(200);
    mock_zb.parent_answers = false;
    while (mock_zb.polls_failed < 3) {
        mock_wait_ms(10);
    }
    mock_zb.parent_answers = true;
    mock_wait_ms(5000);
    mock_zb.parent_answers = false;
    while (mock_zb.polls_failed < 10) {
        mock_wait_ms(10);
    }
    mock_zb.parent_answers = true;
    mock_wait_ms(5000);

    TEST_ASSERT_EQUAL(2, mock_log_count("Parent does not answer"));
    TEST_ASSERT_TRUE(mock_log_has("Parent answers again (failures: 3, over 0.5 s)"));
    TEST_ASSERT_TRUE(mock_log_has("Parent answers again (failures: 7, over 1.5 s)"));
}

TEST_CASE("parent: the light goes off during an outage, and polls slow down", "[app][network][parent]")
{
    /* A link that is only half gone: polls fail, a command still gets through. */
    app_boot_lit(200);
    mock_zb.parent_answers = false;
    mock_wait_ms(2000);
    mock_zb_off();
    mock_wait_ms(4 * POLL_OFF); /* the next polls are 3 s apart, and fail too */
    TEST_ASSERT_FALSE_MESSAGE(mock_log_has("Parent answers again"), "a longer gap between polls taken for an answer");

    mock_zb.parent_answers = true;
    const int64_t last     = mock_zb.last_failed_poll_ms;
    mock_wait_ms(2 * POLL_OFF);
    TEST_ASSERT_EQUAL(1, mock_log_count("Parent answers again"));
    TEST_ASSERT_EQUAL_INT64(last + POLL_OFF + ANSWER_MARGIN, mock_log_ms("Parent answers again"));
}

TEST_CASE("parent: the light comes on during an outage, and polls speed up", "[app][network][parent]")
{
    app_boot_paired(200);
    mock_zb.parent_answers = false;
    mock_wait_ms(2 * POLL_OFF);
    mock_zb_on();
    mock_wait_ms(5000);
    TEST_ASSERT_FALSE(mock_log_has("Parent answers again"));

    mock_zb.parent_answers = true;
    const int64_t last     = mock_zb.last_failed_poll_ms;
    mock_wait_ms(5000);
    TEST_ASSERT_EQUAL(1, mock_log_count("Parent answers again"));
    TEST_ASSERT_EQUAL_INT64(last + POLL_ON + ANSWER_MARGIN, mock_log_ms("Parent answers again"));
}

TEST_CASE("parent: nothing is claimed when the device leaves the network during an outage", "[app][network][parent]")
{
    app_boot_paired(200);
    mock_zb.parent_answers = false;
    while (mock_zb.polls_failed < 1) {
        mock_wait_ms(10);
    }
    mock_zb.permit_join = false; /* it stays off the network */
    mock_zb_leave(false);
    mock_wait_ms(MINUTE_MS);
    TEST_ASSERT_FALSE(mock_log_has("Parent answers again"));
}

/* ---- A parent that is gone for good -------------------------------------- */

TEST_CASE("lost parent: dark, the device restarts after 64 minutes, to rejoin through whatever is in range", "[app][network][parent]")
{
    app_boot_paired(200);
    const int64_t gone     = mock_now_ms();
    mock_zb.parent_answers = false;

    mock_wait_until_ms(gone + ED_TIMEOUT_MS - POLL_OFF - 1000);
    TEST_ASSERT_EQUAL_MESSAGE(MOCK_RUNNING, mock_state(), "restarted before the end-device time-out was up");
    TEST_ASSERT_EQUAL(1, mock_log_count("Parent does not answer"));

    mock_wait_ms(3 * POLL_OFF);
    TEST_ASSERT_EQUAL(MOCK_RESTARTED, mock_state());
    TEST_ASSERT_TRUE(mock_log_has("Parent lost: restarting to rejoin the network"));
    TEST_ASSERT_EQUAL(0, mock_hw.nvs_erases); /* the pairing is kept */
}

TEST_CASE("lost parent: lit, the light stays on and the device keeps polling", "[app][network][parent]")
{
    app_boot_lit(200);
    const int64_t gone     = mock_now_ms();
    mock_zb.parent_answers = false;
    mock_wait_until_ms(gone + ED_TIMEOUT_MS + 10 * MINUTE_MS);

    TEST_ASSERT_EQUAL_MESSAGE(MOCK_RUNNING, mock_state(), "a restart would switch the strip off");
    TEST_ASSERT_EQUAL_UINT32(curve_duty(200), mock_pwm_lowest(gone, mock_now_ms()));
    TEST_ASSERT_INT_WITHIN(1, 10, mock_log_count("Parent lost while the light is on: still polling it, no restart"));

    /* The parent is back: nothing more to do, the light can be switched again. */
    mock_zb.parent_answers = true;
    mock_wait_ms(5000);
    TEST_ASSERT_EQUAL(1, mock_log_count("Parent answers again"));
    mock_zb_off();
    assert_light_matches_stack();
    mock_wait_ms(10 * MINUTE_MS);
    TEST_ASSERT_EQUAL(MOCK_RUNNING, mock_state());
}

TEST_CASE("lost parent: lit and then switched off, the device restarts once the light is out", "[app][network][parent]")
{
    app_boot_lit(200);
    const int64_t gone     = mock_now_ms();
    mock_zb.parent_answers = false;
    mock_wait_until_ms(gone + ED_TIMEOUT_MS + MINUTE_MS);
    TEST_ASSERT_EQUAL(MOCK_RUNNING, mock_state());

    const int64_t t0 = mock_now_ms();
    mock_zb_off(); /* a link that is only half gone lets the command through */
    mock_wait_ms(5000);
    TEST_ASSERT_EQUAL(MOCK_RESTARTED, mock_state());
    TEST_ASSERT_EQUAL_UINT32(0, mock_hw.pwm_duty);
    TEST_ASSERT_EQUAL_INT64_MESSAGE(t0 + STACK_STEP + OFF_FADE, mock_pin_ms(BEC, 0), "the fade-out was cut short");
}
