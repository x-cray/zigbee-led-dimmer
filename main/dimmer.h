#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Called from the dimmer task when the BEC is switched on (true) or fully off (false). */
typedef void (*dimmer_power_cb_t)(bool powered);

/* Drive the BEC switch and PWM pins low straight away. Safe to call before anything else. */
void dimmer_gpio_safe(void);

/* Set up PWM, the brightness curve and the fade task. Call dimmer_gpio_safe() before it. */
esp_err_t dimmer_init(dimmer_power_cb_t power_cb);

/*
 * Fade to a brightness on the Zigbee scale: 0 = off (BEC switched off when the fade
 * ends), 1..254 = dim..full. A new call retargets from wherever the light is now,
 * so it never jumps. Non-blocking; the latest call wins.
 */
void dimmer_set_target(uint8_t level, uint32_t fade_ms);

/* True while the BEC is powered (light on or fading). */
bool dimmer_is_powered(void);

/* Block until the light is fully off and the BEC switched off. Returns false on timeout. */
bool dimmer_wait_off(uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
