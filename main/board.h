#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Board pins that are not part of the dimmer itself. */
#define BOARD_GPIO_RF_SWITCH_EN  3  /* XIAO ESP32-C6 only: low = RF switch powered (Seeed wiki) */
#define BOARD_GPIO_RF_ANT_SELECT 14 /* XIAO ESP32-C6 only: low = ceramic antenna, high = U.FL */
#define BOARD_GPIO_BOOT_BUTTON   9  /* BOOT button on both the XIAO ESP32-C6 and ESP32-H2 boards */

/* XIAO ESP32-C6: select the onboard antenna and hold the RF switch pins through light sleep. */
void board_init(void);

/*
 * Factory-reset gesture: within window_ms after boot, press BOOT and keep it held
 * for hold_ms. (Pressing BOOT *during* reset enters the ROM bootloader instead, so
 * the gesture is: press RESET, release, then press and hold BOOT.)
 */
bool board_boot_button_held(uint32_t window_ms, uint32_t hold_ms);

/* Park the pins before deep sleep: MOSFET drives low and held, RF switch released. */
void board_prepare_deep_sleep(void);

#ifdef __cplusplus
}
#endif
