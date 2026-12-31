/* The board's own pins: antenna switch, BOOT button, and the guard that keeps USB alive. */
#include "unity.h"

#include "board.h"
#include "esp_pm.h"
#include "mock.h"
#include "sdkconfig.h"

#define WINDOW_MS CONFIG_ZB_FACTORY_RESET_WINDOW_MS
#define HOLD_MS   CONFIG_ZB_FACTORY_RESET_HOLD_MS
#define HOUR_MS   (60 * 60 * 1000)

/* As app_main() does it: the guard first, then light sleep is switched on. */
static void start_guard(void)
{
    const esp_pm_config_t pm = {.max_freq_mhz = 160, .min_freq_mhz = 160, .light_sleep_enable = true};
    board_usb_guard_start();
    TEST_ASSERT_EQUAL(ESP_OK, esp_pm_configure(&pm));
}

TEST_CASE("board: selects the onboard antenna and holds the switch pins", "[board]")
{
    board_init();
    TEST_ASSERT_TRUE(mock_hw.pin_output[BOARD_GPIO_RF_SWITCH_EN]);
    TEST_ASSERT_TRUE(mock_hw.pin_output[BOARD_GPIO_RF_ANT_SELECT]);
    TEST_ASSERT_EQUAL(0, mock_hw.pin_level[BOARD_GPIO_RF_SWITCH_EN]);  /* low: the switch is powered */
    TEST_ASSERT_EQUAL(0, mock_hw.pin_level[BOARD_GPIO_RF_ANT_SELECT]); /* low: the ceramic antenna */
    TEST_ASSERT_TRUE_MESSAGE(mock_hw.pin_hold[BOARD_GPIO_RF_SWITCH_EN], "would float in light sleep");
    TEST_ASSERT_TRUE(mock_hw.pin_hold[BOARD_GPIO_RF_ANT_SELECT]);
}

TEST_CASE("board: antenna pins held from a deep sleep are taken over again", "[board][sleep]")
{
    board_init();
    board_prepare_deep_sleep();
    TEST_ASSERT_FALSE(mock_hw.pin_output[BOARD_GPIO_RF_SWITCH_EN]);
    mock_boot(MOCK_BOOT_WAKE);

    board_init();
    TEST_ASSERT_TRUE(mock_hw.pin_output[BOARD_GPIO_RF_SWITCH_EN]);
    TEST_ASSERT_EQUAL(0, mock_hw.pin_level[BOARD_GPIO_RF_SWITCH_EN]);
    TEST_ASSERT_TRUE(mock_hw.pin_hold[BOARD_GPIO_RF_SWITCH_EN]);
}

TEST_CASE("board BOOT button: not pressed, the window just passes", "[board][factory-reset]")
{
    TEST_ASSERT_FALSE(board_boot_button_held(WINDOW_MS, HOLD_MS));
    TEST_ASSERT_INT64_WITHIN(20, MOCK_BOOT_MS + WINDOW_MS, mock_now_ms());
}

TEST_CASE("board BOOT button: pressed in the window and held for 3 s", "[board][factory-reset]")
{
    mock_hw.boot_from_ms  = MOCK_BOOT_MS + 1000;
    mock_hw.boot_until_ms = MOCK_NEVER;
    TEST_ASSERT_TRUE(board_boot_button_held(WINDOW_MS, HOLD_MS));
    TEST_ASSERT_INT64_WITHIN(40, MOCK_BOOT_MS + 1000 + HOLD_MS, mock_now_ms());
    TEST_ASSERT_TRUE(mock_log_has("BOOT pressed: keep holding 3000 ms"));
}

TEST_CASE("board BOOT button: let go before the 3 s are up", "[board][factory-reset]")
{
    mock_hw.boot_from_ms  = MOCK_BOOT_MS + 1000;
    mock_hw.boot_until_ms = MOCK_BOOT_MS + 1000 + HOLD_MS - 100;
    TEST_ASSERT_FALSE(board_boot_button_held(WINDOW_MS, HOLD_MS));
    TEST_ASSERT_TRUE(mock_log_has("BOOT released early, no reset"));
}

TEST_CASE("board BOOT button: pressed only after the window", "[board][factory-reset]")
{
    mock_hw.boot_from_ms  = MOCK_BOOT_MS + WINDOW_MS + 50;
    mock_hw.boot_until_ms = MOCK_NEVER;
    TEST_ASSERT_FALSE(board_boot_button_held(WINDOW_MS, HOLD_MS));
}

TEST_CASE("board USB guard: with no host, light sleep is allowed after 5 s", "[board][usb][sleep]")
{
    start_guard();
    mock_wait_ms(4900);
    TEST_ASSERT_EQUAL(1, mock_hw.no_light_sleep_locks);
    TEST_ASSERT_FALSE(mock_hw.could_light_sleep);

    mock_wait_ms(200);
    TEST_ASSERT_EQUAL(0, mock_hw.no_light_sleep_locks);
    TEST_ASSERT_TRUE(mock_hw.could_light_sleep);
    TEST_ASSERT_TRUE(mock_log_has("No USB host: light sleep allowed"));
}

TEST_CASE("board USB guard: with a host, light sleep stays off for good", "[board][usb][sleep]")
{
    mock_usb_host(0, MOCK_NEVER);
    start_guard();
    mock_wait_ms(4 * HOUR_MS);
    TEST_ASSERT_EQUAL(1, mock_hw.no_light_sleep_locks);
    TEST_ASSERT_FALSE_MESSAGE(mock_hw.could_light_sleep, "one light sleep kills the USB port until the next reset");
    TEST_ASSERT_TRUE(mock_log_has("USB host connected: light sleep stays off until the next reset"));
}

TEST_CASE("board USB guard: a host that is seen and then unplugged still counts", "[board][usb][sleep]")
{
    mock_usb_host(0, 60 * 1000);
    start_guard();
    mock_wait_ms(4 * HOUR_MS);
    TEST_ASSERT_FALSE(mock_hw.could_light_sleep);
}

TEST_CASE("board USB guard: a host that enumerates within 4 s of the start counts", "[board][usb][sleep]")
{
    mock_usb_host(MOCK_BOOT_MS + 4000, MOCK_NEVER); /* seen by the last two of the ten looks */
    start_guard();
    mock_wait_ms(HOUR_MS);
    TEST_ASSERT_FALSE(mock_hw.could_light_sleep);
}

TEST_CASE("board USB guard: the driver's 'connected' at start-up alone does not count", "[board][usb][sleep]")
{
    mock_usb_host(0, MOCK_BOOT_MS + 600); /* seen by the first look only */
    start_guard();
    mock_wait_ms(6000);
    TEST_ASSERT_TRUE(mock_hw.could_light_sleep);
    TEST_ASSERT_TRUE(mock_log_has("No USB host: light sleep allowed"));
}
