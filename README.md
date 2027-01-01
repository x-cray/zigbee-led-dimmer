# Zigbee LED dimmer firmware (6S battery, sleepy end device)

ESP-IDF firmware for the battery-powered 12 V LED strip described in `docs/ZB-battery-powered.md`.
It turns a **Seeed XIAO ESP32-C6** into a sleepy Zigbee end device that:

- exposes a **dimmable light** (On/Off + Level Control) with smooth, gamma-corrected fades;
- reports **battery voltage and percentage** (Power Configuration cluster);
- switches the 6S pack to the 12 V BEC only while the light is on;
- applies a **latched low-voltage cut-off**, then deep-sleeps until the pack is recharged;
- sleeps (automatic light sleep, radio off between polls) whenever the light is off.

Built against **ESP-IDF v5.5.6** and **esp-zigbee-lib 2.1.1**. It is for the XIAO ESP32-C6 only: it uses that board's pins and sets up its antenna switch, and the build stops for any other chip.
It runs on a bare XIAO ESP32-C6: it joins a ZHA network and takes on and off from Home Assistant. Nothing has been tested yet with the pack, the BEC, the MOSFETs or the strip: see "Verify on the bench" below.

## Pins

| Function | XIAO ESP32-C6 | Notes |
|---|---|---|
| Battery divider (ADC1 ch 0) | D0 / GPIO0 | 1 MΩ / 100 kΩ + 100 nF |
| BEC enable (to 2N7000 gate) | D1 / GPIO1 | 10 kΩ pull-down to GND |
| PWM (to IRLZ44N gate) | D2 / GPIO2 | 100 Ω series, 100 kΩ pull-down |
| 3.3 V in | 3V3 pin | from the low-Iq buck, never 5V/BAT |
| Factory reset button | BOOT (GPIO9) | see Pairing |
| RF switch | GPIO3 low, GPIO14 low (set by firmware) | onboard antenna |

The first three pins can be changed in `idf.py menuconfig` under **Dimmer: board**.

## Build and flash

```bash
# ESP-IDF v5.5.x installed and exported (. $IDF_PATH/export.sh)
idf.py build                     # the target, esp32c6, comes from sdkconfig.defaults
idf.py -p PORT flash monitor
```

`PORT` is the board's USB serial port: `/dev/cu.usbmodem…` on macOS (list it with `ls /dev/cu.usbmodem*`), `/dev/ttyACM0` on Linux.

The IDF component manager downloads `espressif/esp-zigbee-lib` (~2.1.1) on the first build.

**Never connect USB while the 6S pack is connected and JP1 is closed.** The board's own 3.3 V regulator and the external buck would both drive the 3V3 rail. Flash with the pack unplugged, or with JP1 open. With JP1 open, USB powers the MCU while the pack feeds the BEC and strip, which is the way to watch the log on the built device.

**Watch out: while a computer is connected over USB, the low-voltage cut-off is off.** The pack has no BMS, so nothing stops a lit strip from over-discharging it then. Keep USB with the pack to short debugging sessions, and keep an eye on the `Pack ... mV` lines in the log.

**Without a pack** the divider's lower resistor pulls the ADC pin to ground, so the pack reads 0 V. Any reading below `BATT_NO_PACK_MV` (5 V) counts as "no pack": the firmware assumes bench power and skips the cut-off. This relies on the divider being fitted. On a bare board the ADC pin floats and can read anything. On a computer that does no harm, because the cut-off is skipped there; on a charger or power bank the cut-off may trip.

**The board stays reachable over USB**, so it can be reflashed without the BOOT button:

- If a USB host (a computer, not a charger) is there in the first seconds after boot, the firmware does not light-sleep until the next reset, and logs `USB host connected: light sleep stays off until the next reset`. Without a host it logs `No USB host: light sleep allowed`. The USB serial port stops working in light sleep and stays dead until the chip is reset, so one light sleep is enough to lose it.
- ESP-IDF's own guard (`CONFIG_USJ_NO_AUTO_LS_ON_CONNECTION`) is also on. It covers a host that is plugged in later, but it is not enough alone: it lets go when a few milliseconds pass without a packet from the host.
- While a USB host is connected the low-voltage cut-off is skipped, so the board never deep-sleeps with a computer attached (deep sleep switches the USB port off). A low reading is only logged: `Pack ... mV (0%), below cut-off, ignored: USB host connected`, and at boot `Pack below cut-off, but a USB host is connected: cut-off skipped`. When a reading at power-up looks like an empty pack, the firmware waits up to 3 s for a host to show up before it sleeps.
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

### When the network goes away

- After a reset the device rejoins its network on its own. A try that fails logs `... failed (0x03), next try in N s`; the wait starts at 1 s and doubles up to 5 min, so a coordinator that stays away does not keep the radio searching. Each try scans for a device of its own network to come in through, and `Comm failed in Rejoin (0x2c3)` or `TcRejoin (0x2c3)` means the scan found none. From the fourth failed round on, the firmware lists the devices it hears, as after a failed search (see below): if the coordinator is in the list, look at its link quality; if it is not, it is out of range or switched off. Press RESET to start again from the 1 s wait.
- While it is on the network and its parent (the device it talks through) stops answering, the Zigbee library keeps polling that parent, and the link picks up again when the parent is back. The log shows `Parent does not answer` at the first poll or frame that fails, the library's `Data poll failed` at each failed poll after it, and `Parent answers again (failures: N, over T s)` when the parent is back. The library reports failed polls but not answered ones, so that last line comes when a poll was due and no failure followed: about half a second after the first poll that got an answer. A parent that has dropped the device from its table in the meantime tells it to rejoin, and the device does so without a restart (`Told to rejoin the network`).
- After 64 minutes without an answer the library reports the parent as lost. It still polls that parent, but it does not look for another one. With the light off, the firmware then restarts (`Parent lost: restarting to rejoin the network`) and rejoins through whatever is in range, as after a reset.
- With the light on it does not restart, because that would switch the strip off (`Parent lost while the light is on: still polling it, no restart`, once a minute). The light stays on, and the device is back in reach when its old parent answers again. If that parent is gone for good, reset the device.
- The library can also rejoin without a restart, but it erases the stored network data first and writes it back only once the rejoin has succeeded. A reset in between, from a flat pack for example, would mean pairing again, so the firmware does not use that.

### If it does not show up

Watch the log (`idf.py -p PORT monitor`) while permit-join is open.

- The wait between tries grows to 5 min, so a device that has been searching for a while can sit out the whole permit-join window. Press RESET after opening permit-join: it searches again within about 3 s.
- `No network to join (0x03), next try in N s`: the try ended without joining. On its own, this means the scan found no network with joining open.
- `Join attempt did not complete; will try again`: it found a network with joining open and started to join, but gave up before it was on the network.
- Lines tagged `zb_stack` come from the Zigbee library. `Comm failed in <step>` names the step at which a try ended: `Discovery` (scanning for a network), `Join` (asking a device on the network to let it in), `Auth` (waiting for the network key) or `TclkUpdate` (exchanging its own key with the coordinator).
- `Comm failed in Join (0x2c3)` is the network layer's "not permitted" (0xC3): the scan found no device to join through. Either nothing was heard, or nothing heard has joining open, or what is open is received too weakly. Each try logs it twice, once per pass over the channels.
- From the fourth failed try on, the firmware then lists every Zigbee device it hears (`ZB_SCAN_LOG`): `PAN 0x…, channel …, from 0x…: RSSI … dBm, link quality …, joining open` or `closed`. `from 0x0000` is a coordinator, anything else a router. Compare the PAN ID and channel with the network settings in ZHA or Zigbee2MQTT. `Scan done: no Zigbee device heard on any channel` points at the radio or the range, not at the network.
- The library skips every device whose link quality is below `link quality needed to join` in the `Scan done` line (`ZB_MIN_JOIN_LQI`). The link quality is a 0 to 255 figure made from signal strength and the radio's own quality reading. Measured on the XIAO ESP32-C6 it is about 95 at -44 dBm, 30 at -63 dBm, 14 at -70 dBm, 6 at -75 dBm, 1 at -79 dBm and 0 from -80 dBm down. The library's default of 75 therefore only accepts a device a metre or two away. This firmware sets 0, which accepts anything that is heard: the radio still works well below -80 dBm (commands arrived at -87 dBm), where the link quality already reads 0. The limit also applies when the device rejoins after a reset.
- `Joined network`, then `On network: PAN ..., channel ..., short ...`: it is on the network. The line before it, `Parent 0x…: link quality … from its beacon, RSSI not measured yet`, says how well the device it talks through was heard in the scan for that join or rejoin, on the same scale as the scan listing (`0x0000` is the coordinator). The library has no RSSI for the parent at that moment.
- After every on, off or level command the firmware logs `Parent 0x…: RSSI … dBm, link quality …`. The RSSI is that of the frame that carried the command, and the link quality covers the last few frames. To see how good a spot is, put the board there and switch the light from Home Assistant.

### Home Assistant

- **ZHA** picks up the light and the battery from the standard clusters.
- **Zigbee2MQTT** doesn't know this model, so it treats it as an unsupported device and builds a definition from its clusters. If the light or battery entity is missing, a small external converter is needed (ask me).
- Fades: set `transition` on the light (Z2M device option or per call in HA). Without a transition the firmware still fades every change over at least `DIMMER_MIN_FADE_MS` (300 ms), and over 500 ms for plain on and plain off.
- Commands sent while the light is off take up to one poll interval (default 3 s) to arrive. While the light is on, the device polls every 250 ms.

## Configuration (`idf.py menuconfig`)

| Menu | Option | Default | What it does |
|---|---|---|---|
| Dimmer: light output | `DIMMER_MIN_DUTY` | 16 / 16383 | Raise until level 1 is just visible |
| | `DIMMER_MAX_DUTY` | 16383 | Lower to cap maximum strip power |
| | `DIMMER_MIN_FADE_MS` | 300 | Fade applied even to "instant" changes (0 = off) |
| | `DIMMER_ON_FADE_MS` / `DIMMER_OFF_FADE_MS` | 500 / 500 | Fades for plain On/Off |
| | `DIMMER_PWM_FREQ_HZ` | 4880 | 14-bit PWM. 4880 is also the highest value the timer can do |
| Dimmer: battery | `BATT_CUTOFF_MV` | 19500 | 3.25 V/cell, for a balance-charged pack without a BMS. 18600 (3.1 V/cell) only behind a BMS with a per-cell cut-off |
| | `BATT_RECOVER_MV` | 21000 | Cut-off stays latched until the pack reads this |
| | `BATT_DIVIDER_RATIO_X10000` | 110000 | Calibration (see below) |
| | `BATT_CUTOFF_RECHECK_MIN` | 60 | Deep-sleep wake interval while cut off |
| Dimmer: Zigbee | `ZB_POLL_OFF_MS` / `ZB_POLL_ON_MS` | 3000 / 250 | Poll interval while off / on |
| | `ZB_MIN_JOIN_LQI` | 0 | Weakest link quality accepted when joining or rejoining: 0 is anything heard, 1 is about -79 dBm. The library's own default, 75, needs about -49 dBm |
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
- Level changes: the Zigbee library carries out every level change itself. For each command it first reports the level it already has, then moves one step every 100 ms. The firmware follows those steps and smooths them.
- Move to Level, which is what Home Assistant sends for a brightness, is handled differently: a raw-frame hook reads its target and transition time, and the dimmer fades there in one go. A light that is switched on with a brightness fades up from dark to that brightness. The library would start it from the brightness stored before.
- The log shows every level the library reports: `Level -> N: fading to T over M ms` when a Move to Level starts, `Level -> N (MoveToLevel to T in progress)` for the library's steps on the way, `Level -> N (fade M ms)` for a step the dimmer follows, and `Level -> N (no change)`.

## Battery cut-off behaviour

- Pack voltage is measured every 60 s while off and every 10 s while on.
- Three consecutive readings below `BATT_CUTOFF_MV` trigger the cut-off. HA gets *off* and 0 %, the light fades out over 2 s, and the device deep-sleeps.
- Every 60 min it wakes, measures and sleeps again, until the pack reads ≥ `BATT_RECOVER_MV`.
  Unplugging the pack to charge clears the latch too. If a pack below the cut-off is connected, the device goes straight back to sleep.
- None of this happens while a USB host (a computer, not a charger or power bank) is connected: the voltage is still measured, logged and reported, but the cut-off is not acted on. See the warning under Build and flash.
- Deep-sleep drain is roughly the board's deep-sleep current plus ~10 µA for the buck and ~20 µA for the divider. That gives months before the cells drop from 3.25 V to 2.5 V. The default cut-off is set for a pack without a BMS: the pack voltage cannot see one weak cell, so the cut-off leaves a margin and the pack must be balance-charged.

## Verify on the bench (before connecting the pack and strip)

Use a current-limited bench supply at 24 V (limit ~0.5 A) in place of the pack.

1. **Wiring check, unpowered:** no continuity between BAT+ and GND. The ADC pin must sit at BAT+ ÷ 11 once powered.
2. **Power up with the strip disconnected:** the device joins. Turn the light on: the BEC output shows 12 V. Turn it off: the BEC input (Q1 drain) drops from the supply voltage to 12 V or less. The output itself decays slowly, because the capacitor across it holds it up.
3. **Strip connected:** check fades at a few transition times, and that level 1 is just visible (adjust `DIMMER_MIN_DUTY`).
4. **Sleep current:** with the light off and USB unplugged (a USB host keeps the firmware awake), measure the supply current after ~30 s. Expect roughly 0.1 to 0.3 mA at 24 V with the D24V7F3. If it's much higher, look for board LEDs or a different regulator.
5. **Cut-off:** do this without a computer on USB, because the cut-off is skipped with one; watch the strip and Home Assistant instead of the log. Set `BATT_CUTOFF_RECHECK_MIN` to 5 for testing. Lower the supply to 19.3 V: the light fades out within ~30 s (lit) or ~3 min (off) and the device sleeps. Raise to 20.5 V: it stays off. Raise to 21.5 V: it recovers at the next wake. Set the option back afterwards.
6. **Calibrate** the divider (above).

## Tests

There are two sets, both written with Unity, the test framework that comes with ESP-IDF.

### On the computer

```bash
make -C test/host
```

This builds the firmware's own source files (`main/*.c`, unchanged) for the computer, against stand-ins for ESP-IDF and for the Zigbee library, and runs 118 tests in under a second. It needs a C compiler and `make`, ESP-IDF for its copy of Unity (`IDF_PATH`, by default `~/esp/esp-idf`), and the Zigbee library's headers, which the first `idf.py build` or `idf.py reconfigure` fetches into `managed_components/`.

```bash
make -C test/host ARGS="cut-off"
```

runs only the tests with that word in their name, tags or file. `ARGS=-l` lists the tests, and `ARGS="-v network"` also prints the firmware's log of each test. A test that fails prints that log by itself.

What they cover:

- **The light** (`test_app_light.c`, `test/cases/test_dimmer.c`, `test_dimmer_host.c`): what the PWM output does for on, off, a brightness with and without a transition time, Step and Stop, and commands that follow each other closely. The light never goes brighter than its target on the way, comes up from dark when switched on with a brightness, and ends in the state Home Assistant shows. The BEC is switched before the fade and after it, and the brightness follows the CIE curve.
- **The network** (`test_app_network.c`): the first join, the rejoin after a reset, the growing waits between tries, the list of devices in range, leaving and being told to rejoin, the poll interval, a parent that stops answering for a while, and a parent that is gone for 64 minutes.
- **The battery** (`test_battery.c`, `test_app_power.c`): reading and state of charge, when the reports go out, the cut-off with its three readings, its latch and its recovery level, and everything that is different with a USB host connected.
- **Staying reachable over USB** (`test_board.c`, `test_app_power.c`): no light sleep and no deep sleep with a computer connected, from power-up on.

How it works: the chip is replaced by a model with a clock of its own, which jumps to the next moment at which something happens, so 64 minutes without a parent take a few milliseconds. The firmware's tasks and timers run as on the chip, one at a time. Every test starts from a reset, in a process of its own.

What they cannot show: anything about the real pins, the radio or the analogue side, and whether the Zigbee library behaves as its stand-in does. Three parts of that stand-in were read from the library's compiled code and checked against logs of the board: how a level command is carried out, the link quality needed to join, and what the firmware hears of a parent that stops answering. The rest is a guess at timing. `test/host/mock/mock_zigbee.h` says which is which.

### On the board

```bash
idf.py -C test/target -p PORT flash monitor
```

This puts a test app on the board in place of the firmware: the dimmer, battery and board code with ESP-IDF's Unity test runner, and no Zigbee. The pairing is kept, because it lives in another partition. After every reset the app runs 14 tests, which takes about 15 s: the dimmer tests from `test/cases`, the same ones the computer runs, and a few for the hardware (the PWM timer takes its settings, the pin carries the duty that was set, the ADC reads, a USB host is seen). Each test prints a line ending in `PASS` or `FAIL`, then comes a summary such as `14 Tests 0 Failures 0 Ignored`, and `Board tests done` every 30 s after that.

- With a pack, BEC and strip connected, the strip lights up while the tests run.
- The test app has no low-voltage cut-off. Do not leave it running on a pack.
- It never sleeps, so the USB port stays up and the firmware can be flashed back at any time.

To get the dimmer back, flash the firmware from the top folder:

```bash
idf.py -p PORT flash monitor
```

All 14 tests passed on a bare board on 31 Dec 2026. They have not been run with the pack, BEC and strip connected.

## Perfboard layout

`kicad/` holds the layout of the circuit on the 5 x 7 cm perfboard, as a KiCad 10 project. The KiCad files are the source: the layout is changed in KiCad. It is a draft: KiCad's checks pass, but the board is not built, and the hole count and some part sizes are assumed. `kicad/README.md` says how to read it, how to run the checks, what to check before soldering and how to change it.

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
| `test/host/` | Tests that run on the computer: the stand-ins (`mock/`), the runner, and the test files |
| `test/cases/` | Tests that run on the computer and on the board |
| `test/target/` | The test app for the board |
| `kicad/` | The perfboard layout as a KiCad project |
