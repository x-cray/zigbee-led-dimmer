/*
 * For the tests of the whole firmware: app_main() with the real dimmer, battery and board
 * code, on the mocked chip and against the mock of the Zigbee library.
 */
#pragma once

#include "unity.h"

#include "curve.h"
#include "dimmer.h"
#include "esp_zigbee.h"
#include "ezbee/zha.h"
#include "mock.h"
#include "mock_zigbee.h"
#include "sdkconfig.h"

void app_main(void);

#define BEC        CONFIG_DIMMER_GPIO_BEC
#define PWM        CONFIG_DIMMER_GPIO_PWM
#define SETTLE_MS  CONFIG_DIMMER_BEC_SETTLE_MS
#define ON_FADE    CONFIG_DIMMER_ON_FADE_MS
#define OFF_FADE   CONFIG_DIMMER_OFF_FADE_MS
#define MIN_FADE   CONFIG_DIMMER_MIN_FADE_MS
#define STACK_STEP 100 /* ms: the library moves a level one step every 100 ms */
#define MINUTE_MS  (60 * 1000)

/* app_main() is through, and the Zigbee task starts, once the window for the BOOT button is over. */
#define APP_UP_MS (MOCK_BOOT_MS + CONFIG_ZB_FACTORY_RESET_WINDOW_MS)

/* Cluster and attribute, for the mock's attribute and report functions */
#define ATTR_ON_OFF          EZB_ZCL_CLUSTER_ID_ON_OFF, EZB_ZCL_ATTR_ON_OFF_ON_OFF_ID
#define ATTR_LEVEL           EZB_ZCL_CLUSTER_ID_LEVEL, EZB_ZCL_ATTR_LEVEL_CURRENT_LEVEL_ID
#define ATTR_BATTERY_VOLTAGE EZB_ZCL_CLUSTER_ID_POWER_CONFIG, EZB_ZCL_ATTR_POWER_CONFIG_BATTERY_VOLTAGE_ID
#define ATTR_BATTERY_PERCENT EZB_ZCL_CLUSTER_ID_POWER_CONFIG, EZB_ZCL_ATTR_POWER_CONFIG_BATTERY_PERCENTAGE_REMAINING_ID

/* Power-up. Comes back when app_main() does, or when the chip has gone to sleep or restarted. */
static inline void app_boot(void)
{
    MOCK_CALL(app_main());
}

/* Power up a device that has been paired before, with a good pack, and wait until it is
 * back on its network. The stack remembers `level` as the brightness from before. */
static inline void app_boot_paired(uint8_t level)
{
    mock_hw.pack_mv        = 24000;
    mock_zb.stored_network = true;
    mock_zb.stored_level   = level;
    app_boot();
    mock_wait_ms(1000);
    TEST_ASSERT_TRUE_MESSAGE(mock_zb.joined, "the device did not get back onto its network");
}

/* The same, and switched on at that brightness. */
static inline void app_boot_lit(uint8_t level)
{
    app_boot_paired(level);
    mock_zb_on();
    mock_wait_ms(2000);
    TEST_ASSERT_EQUAL_UINT32(curve_duty(level), mock_hw.pwm_duty);
}

/* Whatever came before: some seconds later the light is in the state the stack holds, the
 * one Home Assistant shows. */
static inline void assert_light_matches_stack(void)
{
    mock_wait_ms(5000);
    const int level = mock_zb_light_on() ? (mock_zb_level() ? mock_zb_level() : 1) : 0;
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(curve_duty(level), mock_hw.pwm_duty, "the light is not where the stack is");
    TEST_ASSERT_EQUAL_MESSAGE(level > 0, mock_hw.pin_level[BEC], "the BEC does not match the light");
    TEST_ASSERT_EQUAL(MOCK_RUNNING, mock_state());
}

/* Nothing holds light sleep off right now. */
static inline bool light_sleep_possible(void)
{
    return mock_hw.light_sleep_enabled && mock_hw.no_light_sleep_locks == 0;
}
