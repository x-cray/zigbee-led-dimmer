# Zigbee LED dimmer: project notes for Claude

Handoff from a chat session (20 to 23 Dec 2026). Read `docs/ZB-battery-powered.md` for the hardware design and `README.md` for build, pairing and bench steps.

## What this is

Battery-powered (6S Li-ion) 12 V LED strip, controlled over Zigbee from Home Assistant. One MCU board (Seeed XIAO ESP32-C6 or ESP32-H2 SuperMini) acts as a sleepy Zigbee end device, switches the pack to a 12 V BEC (IRF9540N + 2N7000), PWM-dims the strip (IRLZ44N), reports battery voltage, and latches a low-voltage cut-off.

## State

- Firmware compiled cleanly for `esp32c6` and `esp32h2` with ESP-IDF v5.5.6 and esp-zigbee-lib 2.1.1 (the `ezb_*` API, not the older `esp_zb_*` one).
- The fade-selection logic in `main/main.c` and the gamma table in `main/dimmer.c` were unit-tested on a host. Nothing has run on hardware yet.
- Hardware is not built yet. All parts were ordered on 25 Dec 2026: the discrete parts and spare values from Vanallesenmeer.nl, and two Seeed XIAO ESP32-C6 boards and two Pololu D24V7F3 regulators from Kamami.pl.
- The build uses the XIAO ESP32-C6. The ESP32-H2 target still compiles, but no H2 board was bought.

## Still to verify on hardware

1. Sleep current with the light off (estimate 0.1 to 0.3 mA at 24 V with a Pololu D24V7F3).
2. Whether esp-zigbee-lib steps `CurrentLevel` during a transition or jumps to the target. The code handles both; check the log.
3. Poll interval switching (`ezb_nwk_set_keepalive_interval`): 3 s off, 250 ms on.
4. Zigbee2MQTT's generated definition (light + battery). ZHA should work from the standard clusters. An external converter may be needed for Z2M.
5. ADC calibration (`BATT_DIVIDER_RATIO_X10000`) and the cut-off and recovery thresholds.
6. ESP32-H2 SuperMini: WS2812 on GPIO8 and any power LED may raise sleep current.

## Rules of thumb

- Never power the board from USB while the 6S pack is connected (two regulators on 3V3). Flash with the pack unplugged.
- First power-up from a current-limited bench supply, not the pack.
- Pins and all tunables are in `main/Kconfig.projbuild`; per-target defaults are selected by `IDF_TARGET`.
- Build: `idf.py set-target esp32c6` (or `esp32h2`), then `idf.py build flash monitor`.

## Owner preferences

British English, no em dashes.
