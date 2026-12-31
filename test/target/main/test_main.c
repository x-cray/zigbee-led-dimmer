/*
 * Board test app: runs every test once after a reset and prints the result over USB.
 *
 * It must stay flashable over USB without the BOOT button, like the firmware. So it never
 * sleeps: light sleep is not switched on (no esp_pm_configure(), no tickless idle), and
 * nothing in it calls the code that goes to deep sleep. That also means there is NO
 * low-voltage cut-off in this app, whatever is connected.
 */
#include <stdio.h>

#include "unity.h"

#include "board.h"
#include "dimmer.h"
#include "esp_pm.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "port_target.h"

void setUp(void)
{
}

/* Whatever a test did, and however it ended: the light is off afterwards. */
void tearDown(void)
{
    port_light_off();
}

void app_main(void)
{
    dimmer_gpio_safe(); /* both gates low before anything else, as in the firmware */
    board_init();

    /* Nothing switches light sleep on; this lock is there in case that ever changes. */
    esp_pm_lock_handle_t awake;
    if (esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "tests", &awake) == ESP_OK) {
        esp_pm_lock_acquire(awake);
    }

    vTaskDelay(pdMS_TO_TICKS(2000)); /* time for the serial monitor to connect */
    printf("\nZigbee LED dimmer: board tests. They take about 15 s.\n"
           "With a pack, BEC and strip connected, the strip lights up while they run,\n"
           "and this app has no low-voltage cut-off.\n\n");

    UNITY_BEGIN();
    unity_run_all_tests();
    const int failures = UNITY_END();

    for (;;) {
        printf("\nBoard tests done: %s. Reset the board to run them again; flash the firmware\n"
               "from the top folder of the repository to get the dimmer back.\n",
               failures ? "FAILED, see above" : "all passed");
        vTaskDelay(pdMS_TO_TICKS(30000));
    }
}
