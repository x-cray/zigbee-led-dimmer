# Zigbee LED dimmer firmware (6S battery, sleepy end device)

ESP-IDF firmware for the battery-powered 12 V LED strip described in `docs/ZB-battery-powered.md`.
It turns a **Seeed XIAO ESP32-C6** or an **ESP32-H2 SuperMini** into a sleepy Zigbee end device that:

- exposes a **dimmable light** (On/Off + Level Control) with smooth, gamma-corrected fades;
- reports **battery voltage and percentage** (Power Configuration cluster);
- switches the 6S pack to the 12 V BEC only while the light is on;
- applies a **latched low-voltage cut-off**, then deep-sleeps until the pack is recharged;
- sleeps (automatic light sleep, radio off between polls) whenever the light is off.

Built and compiled against **ESP-IDF v5.5.6** and **esp-zigbee-lib 2.1.1** for both `esp32c6` and `esp32h2`.
It has not been run on hardware yet: see "Verify on the bench" below.

## Pins

| Function | XIAO ESP32-C6 | ESP32-H2 SuperMini | Notes |
|---|---|---|---|
| Battery divider (ADC1 ch 0) | D0 / GPIO0 | GPIO1 | 1 MΩ / 100 kΩ + 100 nF |
| BEC enable (to 2N7000 gate) | D1 / GPIO1 | GPIO10 | 10 kΩ pull-down to GND |
| PWM (to IRLZ44N gate) | D2 / GPIO2 | GPIO11 | 100 Ω series, 100 kΩ pull-down |
| 3.3 V in | 3V3 pin | 3V3 pin | from the low-Iq buck, never 5V/BAT |
| Factory reset button | BOOT (GPIO9) | BOOT (GPIO9) | see Pairing |
| RF switch | GPIO3 low, GPIO14 low (set by firmware) | none | onboard antenna |

All pins can be changed in `idf.py menuconfig` under **Dimmer: board**.

**ESP32-H2 SuperMini:** the board has a WS2812 RGB LED on GPIO8 that can draw around half a milliamp even when dark, and some versions also have an always-on power LED. Measure the sleep current. If it's high, remove the LEDs.

## Build and flash

```bash
# ESP-IDF v5.5.x installed and exported (. $IDF_PATH/export.sh)
idf.py set-target esp32c6        # or: idf.py set-target esp32h2
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

The IDF component manager downloads `espressif/esp-zigbee-lib` (~2.1.1) on the first build.

**Never connect USB while the 6S pack is connected.** The board's own 3.3 V regulator and the external buck would both drive the 3V3 rail. Flash with the pack unplugged. With no pack connected the ADC reads ~0 V, and the firmware treats that as "bench power" and skips the cut-off.

## Pairing

1. Open permit-join in Zigbee2MQTT or ZHA.
2. Power the device (pack connected, USB not). When factory new, it searches all channels and joins.
   If it finds no network it retries with back-off (1 s doubling up to 5 min).
3. It shows up as manufacturer `DIY`, model `zb-led-dimmer`, power source *battery*.

**Factory reset:** press and release RESET, then within 2 s press BOOT and **hold it for 3 s**.
This erases the Zigbee network data, and the device searches for a network again. (If you hold BOOT *while* pressing RESET, the chip enters its download mode instead.)

Pair it while the old Zigbee LED controller is unpowered or removed, so that the device picks a mains-powered router as its parent.

### Home Assistant

- **ZHA** picks up the light and the battery from the standard clusters.
- **Zigbee2MQTT** doesn't know this model, so it treats it as an unsupported device and builds a definition from its clusters. If the light or battery entity is missing, a small external converter is needed (ask me).
- Fades: set `transition` on the light (Z2M device option or per call in HA). Without a transition the firmware still fades every change over at least `DIMMER_MIN_FADE_MS` (300 ms), and over 500 ms for plain on and 800 ms for plain off.
- Commands sent while the light is off take up to one poll interval (default 3 s) to arrive. While the light is on, the device polls every 250 ms.

## Configuration (`idf.py menuconfig`)

| Menu | Option | Default | What it does |
|---|---|---|---|
| Dimmer: light output | `DIMMER_MIN_DUTY` | 16 / 16383 | Raise until level 1 is just visible |
| | `DIMMER_MAX_DUTY` | 16383 | Lower to cap maximum strip power |
| | `DIMMER_MIN_FADE_MS` | 300 | Fade applied even to "instant" changes (0 = off) |
| | `DIMMER_ON_FADE_MS` / `DIMMER_OFF_FADE_MS` | 500 / 800 | Fades for plain On/Off |
| | `DIMMER_PWM_FREQ_HZ` | 4880 | 14-bit PWM |
| Dimmer: battery | `BATT_CUTOFF_MV` | 19500 | 3.25 V/cell, for a balance-charged pack without a BMS. 18600 (3.1 V/cell) only behind a BMS with a per-cell cut-off |
| | `BATT_RECOVER_MV` | 21000 | Cut-off stays latched until the pack reads this |
| | `BATT_DIVIDER_RATIO_X10000` | 110000 | Calibration (see below) |
| | `BATT_CUTOFF_RECHECK_MIN` | 60 | Deep-sleep wake interval while cut off |
| Dimmer: Zigbee | `ZB_POLL_OFF_MS` / `ZB_POLL_ON_MS` | 3000 / 250 | Poll interval while off / on |

## Calibrate the battery reading

1. Measure the pack with a multimeter and note what the device reports (log line `Pack ... mV`, or the voltage in HA).
2. New ratio = `110000 × multimeter ÷ reported`. Enter it as `BATT_DIVIDER_RATIO_X10000`, rebuild and flash.

With 1 % resistors this takes the error from up to ±0.5 V down to the ADC's own noise. 16 samples are averaged per reading.

## How the fades work

- PWM: 14-bit at ~4.9 kHz. The Zigbee level (1 to 254) maps through a CIE 1931 lightness curve to the duty, so equal steps look equal.
- A fade task updates the duty every 10 ms, interpolating in level space. A new command retargets from the current brightness, so there are no jumps.
- Turning on: BEC switched on, wait 50 ms, fade up from 0. Turning off: fade to 0, then BEC off.
- Light sleep is blocked while the BEC is powered (the PWM needs the fast clock). The ESP32 then uses ~0.1 W, about 2 % of the strip.
- Transition times: a raw-frame hook reads the transition time from Move to Level and Step commands. The Zigbee library ramps `CurrentLevel` in steps itself, and each step is smoothed. If the library instead jumps straight to the target, the firmware fades over the requested time. Both cases are covered by host tests of this logic.

## Battery cut-off behaviour

- Pack voltage is measured every 60 s while off and every 10 s while on.
- Three consecutive readings below `BATT_CUTOFF_MV` trigger the cut-off. HA gets *off* and 0 %, the light fades out over 2 s, and the device deep-sleeps.
- Every 60 min it wakes, measures and sleeps again, until the pack reads ≥ `BATT_RECOVER_MV`.
  Unplugging the pack to charge clears the latch too. If a pack below the cut-off is connected, the device goes straight back to sleep.
- Deep-sleep drain is roughly the board's deep-sleep current plus ~10 µA for the buck and ~20 µA for the divider. That gives months before the cells drop from 3.25 V to 2.5 V. The default cut-off is set for a pack without a BMS: the pack voltage cannot see one weak cell, so the cut-off leaves a margin and the pack must be balance-charged.

## Verify on the bench (before connecting the pack and strip)

Use a current-limited bench supply at 24 V (limit ~0.5 A) in place of the pack.

1. **Wiring check, unpowered:** no continuity between BAT+ and GND. The ADC pin must sit at BAT+ ÷ 11 once powered.
2. **Power up with the strip disconnected:** the device joins. Turn the light on: the BEC output shows 12 V. Turn it off: the BEC input (Q1 drain) drops from the supply voltage to 12 V or less. The output itself decays slowly, because the capacitor across it holds it up.
3. **Strip connected:** check fades at a few transition times, and that level 1 is just visible (adjust `DIMMER_MIN_DUTY`).
4. **Sleep current:** with the light off, measure the supply current after ~30 s. Expect roughly 0.1 to 0.3 mA at 24 V with the D24V7F3. If it's much higher, look for board LEDs or a different regulator.
5. **Cut-off:** set `BATT_CUTOFF_RECHECK_MIN` to 5 for testing. Lower the supply to 19.3 V: the light fades out within ~30 s (lit) or ~3 min (off) and the device sleeps. Raise to 20.5 V: it stays off. Raise to 21.5 V: it recovers at the next wake. Set the option back afterwards.
6. **Calibrate** the divider (above).

## Files

| File | Contents |
|---|---|
| `main/main.c` | Zigbee device, commissioning, transition tracking, battery reporting, cut-off |
| `main/dimmer.c` | BEC switch, PWM, gamma table, fade task |
| `main/battery.c` | ADC reading, state of charge, latched cut-off, deep sleep |
| `main/board.c` | XIAO RF switch, factory-reset gesture, pin parking for deep sleep |
| `main/Kconfig.projbuild` | All tunables |
| `sdkconfig.defaults` | Light sleep and Zigbee settings |
