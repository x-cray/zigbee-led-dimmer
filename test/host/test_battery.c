/*
 * Pack voltage, state of charge and the low-voltage cut-off, through battery.c's own
 * interface, with board.c as it is.
 *
 * The pin sees 1/11 of the pack and is read in whole millivolts, so a pack voltage comes
 * out in steps of 11 mV, rounded down. Voltages right at a threshold are picked to be a
 * multiple of 11.
 */
#include "unity.h"

#include "battery.h"
#include "board.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mock.h"
#include "sdkconfig.h"

#define BEC         CONFIG_DIMMER_GPIO_BEC
#define PWM         CONFIG_DIMMER_GPIO_PWM
#define FIRST_MS    (MOCK_BOOT_MS + 5000) /* the monitor's first reading */
#define ASK_MS      50                    /* "no USB host" is only believed when asked twice, this far apart */
#define USB_OFF_MS  (CONFIG_BATT_INTERVAL_OFF_S * 1000) /* from one reading to the next, with a USB host */
#define OFF_MS      (USB_OFF_MS + ASK_MS)               /* and without one */
#define ON_MS       (CONFIG_BATT_INTERVAL_ON_S * 1000 + ASK_MS)
#define SWITCH_OFF_MS 8000 /* what the firmware's cut-off callback takes: fade, wait, reports */

static volatile int      s_reports, s_cutoffs;
static battery_reading_t s_last;
static volatile bool     s_light_on;

/* These run in the monitor's task: they record, and assert nothing. */
static void on_report(const battery_reading_t *r)
{
    s_reports++;
    s_last = *r;
}

static void on_cutoff(const battery_reading_t *r)
{
    s_cutoffs++;
    vTaskDelay(pdMS_TO_TICKS(SWITCH_OFF_MS));
}

static bool is_light_on(void)
{
    return s_light_on;
}

/* What app_main() does with the battery at boot. */
static mock_state_t boot(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, battery_init());
    MOCK_CALL(battery_boot_check());
    return mock_state();
}

static void start_monitor(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, battery_init());
    TEST_ASSERT_EQUAL(ESP_OK, battery_start_monitor(on_report, on_cutoff, is_light_on));
}

static void assert_asleep_safely(void)
{
    TEST_ASSERT_EQUAL(MOCK_DEEP_SLEEP, mock_state());
    TEST_ASSERT_EQUAL_UINT64(CONFIG_BATT_CUTOFF_RECHECK_MIN * 60ULL * 1000000, mock_hw.sleep_timer_us);
    TEST_ASSERT_EQUAL(0, mock_hw.pin_level[BEC]);
    TEST_ASSERT_EQUAL(0, mock_hw.pin_level[PWM]);
    TEST_ASSERT_TRUE_MESSAGE(mock_hw.pin_hold[BEC], "the BEC gate is not held low through deep sleep");
    TEST_ASSERT_TRUE_MESSAGE(mock_hw.pin_hold[PWM], "the PWM gate is not held low through deep sleep");
}

/* ---- At boot ------------------------------------------------------------- */

TEST_CASE("battery boot: nothing on the pin counts as no pack, and boots on", "[battery]")
{
    mock_hw.pack_mv = 0;
    TEST_ASSERT_EQUAL(MOCK_RUNNING, boot());
    TEST_ASSERT_TRUE(mock_log_has("Pack 0 mV (0%) - no pack detected, cut-off disabled"));
    TEST_ASSERT_EQUAL_INT64_MESSAGE(MOCK_BOOT_MS, mock_now_ms(), "no reason to wait for a USB host");
}

TEST_CASE("battery boot: a reading below 5 V counts as no pack", "[battery]")
{
    mock_hw.pack_mv = 4950;
    TEST_ASSERT_EQUAL(MOCK_RUNNING, boot());
    TEST_ASSERT_TRUE(mock_log_has("no pack detected"));
}

TEST_CASE("battery boot: a healthy pack boots on at once", "[battery]")
{
    mock_hw.pack_mv = 24000;
    TEST_ASSERT_EQUAL(MOCK_RUNNING, boot());
    TEST_ASSERT_TRUE(mock_log_has("Pack 23991 mV (78%)"));
    TEST_ASSERT_EQUAL_INT64(MOCK_BOOT_MS, mock_now_ms());
}

TEST_CASE("battery boot: an empty pack sends the chip to sleep, after 3 s of waiting for a USB host", "[battery][cut-off]")
{
    mock_hw.pack_mv = 18000;
    boot();
    assert_asleep_safely();
    TEST_ASSERT_GREATER_OR_EQUAL_INT64(3000, mock_now_ms());
    TEST_ASSERT_LESS_THAN_INT64(3200, mock_now_ms());
    TEST_ASSERT_TRUE(mock_log_has("Low-voltage cut-off: deep sleep, re-check in 60 min"));
}

TEST_CASE("battery boot: the cut-off is at 19.5 V", "[battery][cut-off]")
{
    mock_hw.pack_mv = 19503; /* 1773 mV on the pin */
    TEST_ASSERT_EQUAL(MOCK_RUNNING, boot());

    mock_boot(MOCK_BOOT_POWER_ON);
    mock_hw.pack_mv = 19492; /* 1772 mV */
    TEST_ASSERT_EQUAL(MOCK_DEEP_SLEEP, boot());
}

TEST_CASE("battery boot: an empty pack with a USB host connected boots on", "[battery][cut-off][usb]")
{
    mock_hw.pack_mv = 18000;
    mock_usb_host(0, MOCK_NEVER);
    TEST_ASSERT_EQUAL(MOCK_RUNNING, boot());
    TEST_ASSERT_TRUE(mock_log_has("Pack below cut-off, but a USB host is connected: cut-off skipped"));
    TEST_ASSERT_LESS_THAN_INT64(500, mock_now_ms());
}

TEST_CASE("battery boot: a USB host that enumerates late is still seen", "[battery][cut-off][usb]")
{
    mock_hw.pack_mv = 6900; /* a floating pin on the bare board reads like this */
    mock_usb_host(1500, MOCK_NEVER);
    TEST_ASSERT_EQUAL(MOCK_RUNNING, boot());
    TEST_ASSERT_INT64_WITHIN(100, 1550, mock_now_ms());

    mock_boot(MOCK_BOOT_POWER_ON);
    mock_usb_host(2900, MOCK_NEVER);
    TEST_ASSERT_EQUAL(MOCK_RUNNING, boot());
}

TEST_CASE("battery boot: the USB driver's 'connected' at start-up alone does not count", "[battery][cut-off][usb]")
{
    /* The driver starts out saying "connected" and corrects itself after a few ticks. */
    mock_hw.pack_mv = 18000;
    mock_usb_host(0, 200);
    TEST_ASSERT_EQUAL(MOCK_DEEP_SLEEP, boot());
    TEST_ASSERT_GREATER_OR_EQUAL_INT64(3000, mock_now_ms());
}

TEST_CASE("battery boot: one 'no host' from the driver in passing does not count", "[battery][cut-off][usb]")
{
    mock_hw.pack_mv        = 18000;
    mock_hw.usb_dropout_ms = MOCK_BOOT_MS + 15; /* just when the firmware asks */
    mock_usb_host(0, MOCK_NEVER);
    TEST_ASSERT_EQUAL(MOCK_RUNNING, boot());
}

TEST_CASE("battery boot: once cut off, the pack has to come back above 21 V", "[battery][cut-off]")
{
    mock_hw.pack_mv = 19000;
    TEST_ASSERT_EQUAL(MOCK_DEEP_SLEEP, boot());

    /* The hourly re-check: above the cut-off, but not recharged. Back to sleep, and at
     * once: no 3 s wait for a USB host on a timer wake-up. */
    mock_boot(MOCK_BOOT_WAKE);
    mock_hw.pack_mv = 20500;
    boot();
    assert_asleep_safely();
    TEST_ASSERT_LESS_THAN_INT64(500, mock_now_ms());

    mock_boot(MOCK_BOOT_WAKE);
    mock_hw.pack_mv = 20999; /* reads as 20999: one step of the ADC below 21 V */
    TEST_ASSERT_EQUAL(MOCK_DEEP_SLEEP, boot());

    mock_boot(MOCK_BOOT_WAKE);
    mock_hw.pack_mv = 21010;
    TEST_ASSERT_EQUAL(MOCK_RUNNING, boot());
    TEST_ASSERT_TRUE(mock_log_has("Pack recharged, leaving cut-off"));

    /* Out of the cut-off: 20.5 V is a pack in use again. */
    mock_boot(MOCK_BOOT_WAKE);
    mock_hw.pack_mv = 20500;
    TEST_ASSERT_EQUAL(MOCK_RUNNING, boot());
}

TEST_CASE("battery boot: unplugging the pack ends the cut-off", "[battery][cut-off]")
{
    mock_hw.pack_mv = 19000;
    TEST_ASSERT_EQUAL(MOCK_DEEP_SLEEP, boot());

    mock_boot(MOCK_BOOT_POWER_ON); /* the pack was taken off to charge, and is back half full */
    mock_hw.pack_mv = 20500;
    TEST_ASSERT_EQUAL(MOCK_RUNNING, boot());
    TEST_ASSERT_FALSE(mock_log_has("Pack recharged"));
}

TEST_CASE("battery boot: cut off and woken with a USB host connected, it boots on", "[battery][cut-off][usb]")
{
    mock_hw.pack_mv = 19000;
    TEST_ASSERT_EQUAL(MOCK_DEEP_SLEEP, boot());

    mock_boot(MOCK_BOOT_WAKE);
    mock_hw.pack_mv = 20000;
    mock_usb_host(0, MOCK_NEVER);
    TEST_ASSERT_EQUAL(MOCK_RUNNING, boot());
    TEST_ASSERT_TRUE(mock_log_has("cut-off skipped"));
}

TEST_CASE("battery boot: without ADC calibration it warns and still reads", "[battery]")
{
    mock_hw.adc_calibrated = false;
    mock_hw.pack_mv        = 24000;
    TEST_ASSERT_EQUAL(MOCK_RUNNING, boot());
    TEST_ASSERT_TRUE(mock_log_has("No ADC calibration in eFuse"));
    TEST_ASSERT_TRUE(mock_log_has("Pack 23980 mV"));
}

/* ---- While running ------------------------------------------------------- */

TEST_CASE("battery monitor: reads 5 s after start, then every minute, every 10 s while the light is on", "[battery]")
{
    mock_hw.pack_mv = 24000;
    start_monitor();

    mock_wait_until_ms(FIRST_MS - 1);
    TEST_ASSERT_EQUAL(0, s_reports);
    mock_wait_ms(1 + ASK_MS);
    TEST_ASSERT_EQUAL(1, s_reports);
    TEST_ASSERT_EQUAL_UINT32(23991, s_last.pack_mv);
    TEST_ASSERT_TRUE(s_last.present);

    mock_wait_ms(10 * OFF_MS);
    TEST_ASSERT_EQUAL(11, s_reports);

    s_light_on = true; /* counts from the reading after this one */
    mock_wait_ms(OFF_MS);
    TEST_ASSERT_EQUAL(12, s_reports);
    mock_wait_ms(10 * ON_MS);
    TEST_ASSERT_EQUAL(22, s_reports);
    TEST_ASSERT_EQUAL(0, s_cutoffs);
}

TEST_CASE("battery monitor: state of charge follows the cell voltage", "[battery]")
{
    /* Cell voltages that the ADC reads exactly (multiples of 11 mV), and the charge that
     * the firmware's table gives for them, straight lines between its points. */
    static const struct {
        uint32_t cell_mv;
        uint8_t  percent;
    } points[] = {{4202, 100}, {4103, 90}, {4048, 84}, {3850, 62}, {3751, 50}, {3652, 37},
                  {3553, 24},  {3300, 5},  {3102, 0},  {3003, 0}};

    mock_usb_host(0, MOCK_NEVER); /* so that the low ones are only read */
    mock_hw.pack_mv = 25212;
    start_monitor();
    mock_wait_until_ms(FIRST_MS);
    TEST_ASSERT_EQUAL_UINT8(100, s_last.percent);
    for (size_t i = 0; i < sizeof(points) / sizeof(points[0]); i++) {
        mock_hw.pack_mv = points[i].cell_mv * CONFIG_BATT_CELLS;
        mock_wait_ms(USB_OFF_MS);
        TEST_ASSERT_EQUAL_UINT32(points[i].cell_mv * CONFIG_BATT_CELLS, s_last.pack_mv);
        TEST_ASSERT_EQUAL_UINT8(points[i].percent, s_last.percent);
    }

    /* And it never goes up while the pack goes down. */
    uint8_t last = 100;
    for (uint32_t pack_mv = 25740; pack_mv >= 17820; pack_mv -= 66) {
        mock_hw.pack_mv = pack_mv;
        mock_wait_ms(USB_OFF_MS);
        TEST_ASSERT_LESS_OR_EQUAL_UINT8(last, s_last.percent);
        last = s_last.percent;
    }
    TEST_ASSERT_EQUAL_UINT8(0, last);
}

TEST_CASE("battery monitor: no pack is reported as such, and never cuts off", "[battery][cut-off]")
{
    mock_hw.pack_mv = 0;
    start_monitor();
    mock_wait_ms(4 * 60 * 60 * 1000);
    TEST_ASSERT_FALSE(s_last.present);
    TEST_ASSERT_EQUAL_UINT8(0, s_last.percent);
    TEST_ASSERT_EQUAL(0, s_cutoffs);
    TEST_ASSERT_EQUAL(MOCK_RUNNING, mock_state());
}

TEST_CASE("battery monitor: a healthy pack never cuts off", "[battery][cut-off]")
{
    mock_hw.pack_mv = 24000;
    start_monitor();
    mock_wait_ms(200 * OFF_MS);
    TEST_ASSERT_GREATER_OR_EQUAL(200, s_reports);
    TEST_ASSERT_EQUAL(0, s_cutoffs);
    TEST_ASSERT_EQUAL(MOCK_RUNNING, mock_state());
    TEST_ASSERT_FALSE(mock_log_has("Below cut-off"));
}

TEST_CASE("battery monitor: the third low reading in a row cuts off", "[battery][cut-off]")
{
    mock_hw.pack_mv = 19000;
    start_monitor();

    mock_wait_until_ms(FIRST_MS + ASK_MS + OFF_MS);
    TEST_ASSERT_EQUAL(0, s_cutoffs);
    TEST_ASSERT_TRUE(mock_log_has("Below cut-off (2/3)"));
    TEST_ASSERT_EQUAL(MOCK_RUNNING, mock_state());

    mock_wait_ms(OFF_MS);
    TEST_ASSERT_EQUAL_MESSAGE(1, s_cutoffs, "the light is to be switched off first");
    TEST_ASSERT_EQUAL(3, s_reports);
    TEST_ASSERT_EQUAL(MOCK_RUNNING, mock_state());

    mock_wait_ms(SWITCH_OFF_MS + 100);
    assert_asleep_safely();
    /* the antenna switch is let go of: the radio is off in deep sleep */
    TEST_ASSERT_FALSE(mock_hw.pin_hold[BOARD_GPIO_RF_SWITCH_EN]);
    TEST_ASSERT_FALSE(mock_hw.pin_output[BOARD_GPIO_RF_SWITCH_EN]);
    TEST_ASSERT_FALSE(mock_hw.pin_hold[BOARD_GPIO_RF_ANT_SELECT]);
    TEST_ASSERT_FALSE(mock_hw.pin_output[BOARD_GPIO_RF_ANT_SELECT]);

    /* and the cut-off is latched: at the re-check 20.5 V is not enough */
    mock_boot(MOCK_BOOT_WAKE);
    mock_hw.pack_mv = 20500;
    TEST_ASSERT_EQUAL(MOCK_DEEP_SLEEP, boot());
}

TEST_CASE("battery monitor: a good reading in between starts the count again", "[battery][cut-off]")
{
    mock_hw.pack_mv = 19000;
    start_monitor();
    mock_wait_until_ms(FIRST_MS + ASK_MS + OFF_MS); /* two low readings */
    mock_hw.pack_mv = 20000;               /* the load is off, the pack recovers a little */
    mock_wait_ms(OFF_MS);
    mock_hw.pack_mv = 19000;
    mock_wait_ms(2 * OFF_MS); /* two more low ones */
    TEST_ASSERT_EQUAL(0, s_cutoffs);
    TEST_ASSERT_EQUAL(MOCK_RUNNING, mock_state());

    mock_wait_ms(OFF_MS);
    TEST_ASSERT_EQUAL(1, s_cutoffs);
}

TEST_CASE("battery monitor: with the light on, a flat pack is cut off within 30 s", "[battery][cut-off]")
{
    mock_hw.pack_mv = 24000;
    s_light_on      = true;
    start_monitor();
    mock_wait_until_ms(FIRST_MS + ASK_MS);

    const int64_t t0 = mock_now_ms();
    mock_hw.pack_mv  = 19000;
    mock_wait_ms(60 * 1000);
    TEST_ASSERT_EQUAL(1, s_cutoffs);
    TEST_ASSERT_LESS_OR_EQUAL_INT64(3 * ON_MS, mock_log_ms("Below cut-off (3/3)") - t0);
}

TEST_CASE("battery monitor: with a USB host connected a low reading is logged and ignored", "[battery][cut-off][usb]")
{
    mock_hw.float_lo_mv = 2500; /* the bare board: the pin floats, either side of the 5 V "no pack" line */
    mock_hw.float_hi_mv = 7400;
    mock_usb_host(0, MOCK_NEVER);
    start_monitor();
    mock_wait_ms(200 * USB_OFF_MS);

    TEST_ASSERT_EQUAL(0, s_cutoffs);
    TEST_ASSERT_EQUAL(MOCK_RUNNING, mock_state());
    TEST_ASSERT_GREATER_THAN(0, mock_log_count("below cut-off, ignored: USB host connected"));
    TEST_ASSERT_FALSE(mock_log_has("Below cut-off ("));
}

TEST_CASE("battery monitor: one 'no host' from the driver in passing does not start the count", "[battery][cut-off][usb]")
{
    mock_hw.pack_mv        = 18000;
    mock_hw.usb_dropout_ms = FIRST_MS - 1; /* the flag drops just as the first reading is taken */
    mock_usb_host(0, MOCK_NEVER);
    start_monitor();
    mock_wait_until_ms(FIRST_MS + ASK_MS + 10 * USB_OFF_MS);
    TEST_ASSERT_EQUAL(11, s_reports);
    TEST_ASSERT_FALSE(mock_log_has("Below cut-off ("));
    TEST_ASSERT_EQUAL(0, s_cutoffs);
}

TEST_CASE("battery monitor: the cut-off works again once the USB host is unplugged", "[battery][cut-off][usb]")
{
    mock_hw.pack_mv = 18000;
    mock_usb_host(0, 100 * 1000);
    start_monitor();

    mock_wait_until_ms(100 * 1000);
    TEST_ASSERT_FALSE(mock_log_has("Below cut-off ("));
    mock_wait_ms(3 * OFF_MS + SWITCH_OFF_MS + 100);
    TEST_ASSERT_EQUAL(1, s_cutoffs);
    assert_asleep_safely();
}

TEST_CASE("battery monitor: a USB host plugged in while the light is switched off gets a restart, not sleep", "[battery][cut-off][usb]")
{
    mock_hw.pack_mv = 18000;
    mock_usb_host(FIRST_MS + 2 * OFF_MS + 4000, MOCK_NEVER);
    start_monitor();
    mock_wait_ms(3 * OFF_MS + SWITCH_OFF_MS + 1000);

    TEST_ASSERT_EQUAL(1, s_cutoffs);
    TEST_ASSERT_EQUAL_MESSAGE(MOCK_RESTARTED, mock_state(), "deep sleep would switch the USB port off");
    TEST_ASSERT_TRUE(mock_log_has("USB host connected: restarting instead of the cut-off sleep"));

    /* After that restart the boot check finds the host, and the chip stays up. */
    mock_boot(MOCK_BOOT_RESET);
    mock_usb_host(0, MOCK_NEVER);
    TEST_ASSERT_EQUAL(MOCK_RUNNING, boot());
}
