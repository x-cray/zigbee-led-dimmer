#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t pack_mv; /* pack voltage, calibrated */
    uint8_t  percent; /* rough state of charge from resting voltage, 0..100 */
    bool     present; /* false when the reading looks like no pack (USB bench power) */
} battery_reading_t;

typedef void (*battery_report_cb_t)(const battery_reading_t *reading);
/* Called once when the cut-off trips. Expected to switch the light off and then call
 * battery_enter_cutoff_sleep(), which does not return. */
typedef void (*battery_cutoff_cb_t)(const battery_reading_t *reading);
typedef bool (*battery_is_light_on_t)(void);

esp_err_t battery_init(void);
esp_err_t battery_read(battery_reading_t *out);

/*
 * Run at boot, before Zigbee starts. If the cut-off is latched and the pack has not
 * been recharged above CONFIG_BATT_RECOVER_MV, or a pack below the cut-off was just
 * connected, this goes straight back into deep sleep and does not return.
 */
void battery_boot_check(void);

esp_err_t battery_start_monitor(battery_report_cb_t report_cb, battery_cutoff_cb_t cutoff_cb,
                                battery_is_light_on_t is_light_on);

/* Latch the cut-off and deep-sleep, waking every CONFIG_BATT_CUTOFF_RECHECK_MIN minutes.
 * While a USB host is connected it stays awake instead, with the load held off, so the
 * board can still be flashed; it restarts if the pack recovers or goes away. */
void battery_enter_cutoff_sleep(void) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif
