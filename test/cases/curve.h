/* The duty a brightness level should give, worked out apart from the firmware's own table. */
#pragma once

#include <math.h>
#include <stdint.h>

#include "sdkconfig.h"

/* Zigbee level (0 to 254, fractions allowed) to PWM duty: the level is taken as perceived
 * lightness L* (0 to 100) and turned into relative luminance with the CIE 1931 formula. */
static inline uint32_t curve_duty(double level)
{
    if (level <= 0.0) {
        return 0;
    }
    const double lstar = 100.0 * level / 254.0;
    const double y     = lstar <= 8.0 ? lstar / 903.3 : pow((lstar + 16.0) / 116.0, 3.0);
    return (uint32_t)lround(CONFIG_DIMMER_MIN_DUTY + y * (CONFIG_DIMMER_MAX_DUTY - CONFIG_DIMMER_MIN_DUTY));
}
