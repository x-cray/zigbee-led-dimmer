# Zigbee LED dimmer firmware (6S battery, sleepy end device)

ESP-IDF firmware for the battery-powered 12 V LED strip described in `docs/ZB-battery-powered.md`.
It turns a **Seeed XIAO ESP32-C6** or an **ESP32-H2 SuperMini** into a sleepy Zigbee end device that:

- exposes a **dimmable light** (On/Off + Level Control) with smooth, gamma-corrected fades;
- reports **battery voltage and percentage** (Power Configuration cluster);
- switches the 6S pack to the 12 V BEC only while the light is on;
- applies a **latched low-voltage cut-off**, then deep-sleeps until the pack is recharged;
- sleeps (automatic light sleep, radio off between polls) whenever the light is off.

Built and compiled against **ESP-IDF v5.5.6** and **esp-zigbee-lib 2.1.1** for both `esp32c6` and `esp32h2`.
It runs on a bare XIAO ESP32-C6: it joins a ZHA network and takes on and off from Home Assistant. Nothing has been tested yet with the pack, the BEC, the MOSFETs or the strip: see "Verify on the bench" below.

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
idf.py -p PORT flash monitor
```

`PORT` is the board's USB serial port: `/dev/cu.usbmodem…` on macOS (list it with `ls /dev/cu.usbmodem*`), `/dev/ttyACM0` on Linux.

The IDF component manager downloads `espressif/esp-zigbee-lib` (~2.1.1) on the first build.

**Never connect USB while the 6S pack is connected.** The board's own 3.3 V regulator and the external buck would both drive the 3V3 rail. Flash with the pack unplugged.

**Without a pack** the divider's lower resistor pulls the ADC pin to ground, so the pack reads 0 V. Any reading below `BATT_NO_PACK_MV` (5 V) counts as "no pack": the firmware assumes bench power and skips the cut-off. This relies on the divider being fitted. On a bare board the ADC pin floats and can read anything, so the cut-off may trip there.

**The board stays reachable over USB**, so it can be reflashed without the BOOT button:

- If a USB host (a computer, not a charger) is there in the first seconds after boot, the firmware does not light-sleep until the next reset, and logs `USB host connected: light sleep stays off until the next reset`. Without a host it logs `No USB host: light sleep allowed`. The USB serial port stops working in light sleep and stays dead until the chip is reset, so one light sleep is enough to lose it.
- ESP-IDF's own guard (`CONFIG_USJ_NO_AUTO_LS_ON_CONNECTION`) is also on. It covers a host that is plugged in later, but it is not enough alone: it lets go when a few milliseconds pass without a packet from the host.
- If the cut-off trips while a USB host is connected, the firmware holds the load off and stays awake instead of deep-sleeping. It logs `Cut-off hold` every 5 s, and restarts once the reading recovers or drops to "no pack". Unplug USB to let it sleep.
- After a crash it waits 5 s before rebooting, which leaves time to start a flash.

If the port is listed but the flash fails with `No serial data received`, put the chip in download mode by hand: hold BOOT, press and release RESET, release BOOT. Then flash, and press RESET afterwards if the firmware does not start.

## Pairing

1. Open permit-join in Zigbee2MQTT or ZHA.
2. Power the device (pack connected, USB not). When factory new, it searches all channels and joins.
   If it finds no network it retries with back-off (1 s doubling up to 5 min).
3. It shows up as manufacturer `DIY`, model `zb-led-dimmer`, power source *battery*.

**Factory reset:** press and release RESET, then within 2 s press BOOT and **hold it for 3 s**.
This erases the Zigbee network data, and the device searches for a network again. (If you hold BOOT *while* pressing RESET, the chip enters its download mode instead.)
Without the buttons: `idf.py -p PORT erase-flash flash` over USB erases the network data along with everything else and writes the firmware again.

Pair it while the old Zigbee LED controller is unpowered or removed, so that the device picks a mains-powered router as its parent.

### If it does not show up

Watch the log (`idf.py -p PORT monitor`) while permit-join is open.

- The wait between tries grows to 5 min, so a device that has been searching for a while can sit out the whole permit-join window. Press RESET after opening permit-join: it searches again within about 3 s.
- `No network to join (0x03), next try in N s`: the try ended without joining. On its own, this means the scan found no network with joining open.
- `Join attempt did not complete; will try again`: it found a network with joining open and started to join, but gave up before it was on the network.
- Lines tagged `zb_stack` come from the Zigbee library. `Comm failed in <step>` names the step at which a try ended: `Discovery` (scanning for a network), `Join` (asking a device on the network to let it in), `Auth` (waiting for the network key) or `TclkUpdate` (exchanging its own key with the coordinator).
- `Comm failed in Join (0x2c3)` is the network layer's "not permitted" (0xC3): the scan found no device to join through. Either nothing was heard, or nothing heard has joining open, or what is open is received too weakly. Each try logs it twice, once per pass over the channels.
- From the fourth failed try on, the firmware then lists every Zigbee device it hears (`ZB_SCAN_LOG`): `PAN 0x…, channel …, from 0x…: RSSI … dBm, link quality …, joining open` or `closed`. `from 0x0000` is a coordinator, anything else a router. Compare the PAN ID and channel with the network settings in ZHA or Zigbee2MQTT. `Scan done: no Zigbee device heard on any channel` points at the radio or the range, not at the network.
- The library skips every device whose link quality is below `link quality needed to join` in the `Scan done` line (`ZB_MIN_JOIN_LQI`). The link quality is a 0 to 255 figure made from signal strength and the radio's own quality reading. Measured on the XIAO ESP32-C6 it is about 95 at -44 dBm, 30 at -63 dBm, 14 at -70 dBm, 6 at -75 dBm, 1 at -79 dBm and 0 from -80 dBm down. The library's default of 75 therefore only accepts a device a metre or two away, so this firmware sets 1, which reaches down to about -79 dBm. A device heard more weakly than that reads 0 and is still skipped; set 0 to accept anything that is heard.
- `Joined network`, then `On network: PAN ..., channel ..., short ...`: it is on the network. The line before it, `Parent 0x…: link quality … from its beacon, RSSI not measured yet`, says how well the device it talks through was heard in the scan for that join or rejoin, on the same scale as the scan listing (`0x0000` is the coordinator). The library has no RSSI for the parent at that moment.
- After every on, off or level command the firmware logs `Parent 0x…: RSSI … dBm, link quality …`. The RSSI is that of the frame that carried the command, and the link quality covers the last few frames. To see how good a spot is, put the board there and switch the light from Home Assistant.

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
| | `ZB_MIN_JOIN_LQI` | 1 | Weakest link quality accepted when joining: 1 is about -79 dBm, 0 is anything heard. The library's own default, 75, needs about -49 dBm |
| | `ZB_SCAN_LOG` | on | After a failed search, log every Zigbee device in range |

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
4. **Sleep current:** with the light off and USB unplugged (a USB host keeps the firmware awake), measure the supply current after ~30 s. Expect roughly 0.1 to 0.3 mA at 24 V with the D24V7F3. If it's much higher, look for board LEDs or a different regulator.
5. **Cut-off:** set `BATT_CUTOFF_RECHECK_MIN` to 5 for testing. Lower the supply to 19.3 V: the light fades out within ~30 s (lit) or ~3 min (off) and the device sleeps. Raise to 20.5 V: it stays off. Raise to 21.5 V: it recovers at the next wake. Set the option back afterwards.
6. **Calibrate** the divider (above).

## Files

| File | Contents |
|---|---|
| `main/main.c` | Zigbee device, commissioning, transition tracking, battery reporting, cut-off |
| `main/dimmer.c` | BEC switch, PWM, gamma table, fade task |
| `main/battery.c` | ADC reading, state of charge, latched cut-off, deep sleep |
| `main/board.c` | XIAO RF switch, factory-reset gesture, pin parking for deep sleep |
| `main/zb_log.c` | Passes the Zigbee library's warnings and messages to the log (tag `zb_stack`) |
| `main/Kconfig.projbuild` | All tunables |
| `sdkconfig.defaults` | Light sleep and Zigbee settings |
