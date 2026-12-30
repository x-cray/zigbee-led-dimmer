/*
 * The Zigbee library reports through ezb_plat_log(). Its built-in version prints errors
 * only and drops the rest. This one hands every message to the ESP log under the tag
 * "zb_stack", so the usual log level decides what is shown. That brings out the
 * library's warnings, such as "Comm failed in Auth (0x..)", which names the step at
 * which a join attempt failed.
 *
 * The steps it names are Discovery (looking for a network), Join (asking a device on the
 * network to let it in), Auth (waiting for the network key), DevAnnce and TclkUpdate.
 */
#include <stdarg.h>
#include <stdio.h>

#include "esp_log.h"
#include "ezbee/platform/log.h"

static const char *TAG = "zb_stack";

void ezb_plat_log(ezb_log_level_t log_level, const char *format, ...)
{
    esp_log_level_t level;
    switch (log_level) {
    case EZB_LOG_LEVEL_ERROR:
        level = ESP_LOG_ERROR;
        break;
    case EZB_LOG_LEVEL_WARN:
        level = ESP_LOG_WARN;
        break;
    case EZB_LOG_LEVEL_INFO:
        level = ESP_LOG_INFO;
        break;
    case EZB_LOG_LEVEL_DEBUG:
        level = ESP_LOG_DEBUG;
        break;
    case EZB_LOG_LEVEL_VERBOSE:
        level = ESP_LOG_VERBOSE;
        break;
    default:
        return;
    }
    if (level > esp_log_level_get(TAG)) {
        return;
    }

    /* Format first, so the message goes out as one line even when other tasks log too.
     * The library's own messages are at most 128 characters. */
    char    line[160];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    ESP_LOG_LEVEL(level, TAG, "%s", line);
}
