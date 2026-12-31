# Zigbee LED dimmer: project notes for Claude

## What this is

Battery-powered (6S Li-ion) 12 V LED strip, controlled over Zigbee from Home Assistant. One MCU board (Seeed XIAO ESP32-C6 or ESP32-H2 SuperMini) acts as a sleepy Zigbee end device, switches the pack to a 12 V BEC (IRF9540N + 2N7000), PWM-dims the strip (IRLZ44N), reports battery voltage, and latches a low-voltage cut-off.

## State

- Firmware compiled cleanly for `esp32c6` and `esp32h2` with ESP-IDF v5.5.6 and esp-zigbee-lib 2.1.1 (the `ezb_*` API, not the older `esp_zb_*` one).
- The fade-selection logic in `main/main.c` and the gamma table in `main/dimmer.c` were unit-tested on a host. On 30 Dec 2026 the firmware was flashed to a bare XIAO ESP32-C6 over USB: it boots, starts the Zigbee stack and searches for a network.
- On 31 Dec 2026 the bare board joined the owner's ZHA network on the first try, and on and off from Home Assistant reached it (500 ms and 800 ms fades, BEC on and off in the log). It took one change to get there: the library skips any device heard with a link quality below 75, which this radio only reaches at about -49 dBm, and the coordinator is heard at about -78 dBm. The firmware sets the limit itself (`ZB_MIN_JOIN_LQI`, 1 at the owner's choice, about -79 dBm). The log tools that found this stay in: the library's warnings under the tag `zb_stack`, and a list of the devices in range after a failed search (`ZB_SCAN_LOG`). A `Parent` line gives the parent's RSSI and link quality after every command; at a join the library has only the link quality of the parent's beacon and gives 127 as the RSSI, which the line reports as not measured yet. The owner saw it working on the board that day. After a reset the board came back onto the network on its own in about 5 s, after two `Comm failed in Rejoin (0x2c3)`, and took commands again. The coordinator link is weak, so expect failed tries like those and missed polls where the board sits now.
- Nothing has been tested with the pack, the BEC, the MOSFETs or the strip.
- That evening the USB port went dead about 21 minutes after boot, with only ESP-IDF's guard (`CONFIG_USJ_NO_AUTO_LS_ON_CONNECTION`) holding light sleep off: the Mac still listed the device, no data passed, and esptool failed with `No serial data received`. The likely cause is one light sleep after that guard let go for a moment (it tolerates 3 ms without a start-of-frame packet, and late ticks are handled in a burst); this was not proven. The firmware now holds its own lock for a whole USB session (`board_usb_guard_start` in `main/board.c`).
- Hardware is not built yet. All parts were ordered on 25 Dec 2026: the discrete parts and spare values from Vanallesenmeer.nl, and two Seeed XIAO ESP32-C6 boards and two Pololu D24V7F3 regulators from Kamami.pl.
- The build uses the XIAO ESP32-C6. The ESP32-H2 target still compiles, but no H2 board was bought.

## Still to verify on hardware

1. Sleep current with the light off (estimate 0.1 to 0.3 mA at 24 V with a Pololu D24V7F3).
2. Whether esp-zigbee-lib steps `CurrentLevel` during a transition or jumps to the target. The code handles both; check the log.
3. Poll interval switching (`ezb_nwk_set_keepalive_interval`): 3 s off, 250 ms on.
4. Zigbee2MQTT's generated definition (light + battery). ZHA should work from the standard clusters. An external converter may be needed for Z2M.
5. ADC calibration (`BATT_DIVIDER_RATIO_X10000`) and the cut-off and recovery thresholds.
6. ESP32-H2 SuperMini: WS2812 on GPIO8 and any power LED may raise sleep current.
7. The cut-off hold with a USB host connected (stay awake, load held off, `Cut-off hold` in the log) has not been seen working yet. On a bare board the floating battery pin read 3.2 V and 5.3 V pack-equivalent, either side of the 5 V "no pack" threshold, so it can trip there.
8. Battery voltage reports. On 31 Dec 2026 the log showed `Report 0x0001/0x0020 failed (0x0005)` at every battery reading: the library creates BatteryVoltage as read-only and will not report it. The firmware now marks it reportable, and the library accepted that at start-up. Whether a report then goes out has not been seen: the first reading after a reset lands at about 7.5 s, around the moment the board rejoins, so judge by the second one, about 67 s after boot. Check that the warning is gone there (ZHA may need its Reconfigure button first), and that ZHA shows the light with brightness and the battery.
9. The USB session guard: with the board on USB for 30 minutes or more, the log keeps coming and a flash still starts without the BOOT button. On 31 Dec 2026 the guard latched 7.4 s after boot (`USB host connected: light sleep stays off until the next reset`) and the log was still coming after 5 minutes; the 30-minute check is still open.

## Rules of thumb

- Never power the board from USB while the 6S pack is connected (two regulators on 3V3). Flash with the pack unplugged.
- First power-up from a current-limited bench supply, not the pack.
- The firmware must stay flashable over USB without the BOOT button: if a USB host is there in the first seconds after boot it never light-sleeps until the next reset, and while a host is connected the cut-off never deep-sleeps (it holds the load off and waits). One light sleep kills the USB port until the chip is reset. Keep that property when changing sleep or cut-off code, and measure sleep current with USB unplugged.
- Pins and all tunables are in `main/Kconfig.projbuild`; per-target defaults are selected by `IDF_TARGET`.
- Build: `idf.py set-target esp32c6` (or `esp32h2`), then `idf.py build flash monitor`.
