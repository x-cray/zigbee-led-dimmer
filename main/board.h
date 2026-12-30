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

/*
 * Call once at boot, before light sleep is enabled. Light sleep cuts the USB serial port
 * off, and the port then stays dead until the chip is reset. So if a USB host (a computer,
 * not a charger) is there in the first seconds after boot, light sleep stays off until
 * the next reset. Without a host, light sleep is allowed after those seconds.
 */
void board_usb_guard_start(void);

/* Drive the BEC switch and the PWM gate low and hold them there until the next boot. */
void board_hold_load_off(void);

/* Park the pins before deep sleep: MOSFET drives low and held, RF switch released. */
void board_prepare_deep_sleep(void);

#ifdef __cplusplus
}
#endif
