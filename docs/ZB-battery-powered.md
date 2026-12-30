# 6S Li-Ion Powered Zigbee LED Dimmer

_The drawn schematic, the order list and a bench swap table are in `docs/schematic-and-order.html`. Section 11 describes an alternative direct-drive design that was not chosen._

## 1. Project Goal & Constraints

- **Objective:** Power a 12 V single-colour LED strip (14 W max rated, ~4.8 W at the desired dimmed brightness) as a Zigbee light in Home Assistant, from a **6S Li-ion pack built from six 5,300 mAh cells (~118 Wh nominal, ~100 Wh usable)**.
- **Existing hardware:**
  - 12 V single-colour LED strip
  - Mateksys mBEC12S BEC, set to 12 V (6 to 60 V in, 2 A continuous at 24 V in, standby current under 5 mA)
- **Pack:** six 5,300 mAh Li-ion cells assembled as 6S (18.0 V empty to 25.2 V full), without a BMS and balance-charged. The firmware cut-off at 19.5 V stands in for the BMS: see section 10.
- **Replaces:** an off-the-shelf Zigbee LED controller on the same pack and BEC. As a mains-style Zigbee router it has to keep its receiver on all the time, which is most of its 15 mA idle draw.
- **Measured with that controller (at 24 V):**
  - Idle (BEC + Zigbee LED controller): `0.015 A` (~0.36 W) → ~12 days pure standby.
  - Active (strip at target brightness): `0.20 A` (~4.8 W) → ~21 hours continuous.
- **Problems solved:**
  1. **Standby drain:** nothing but the sleeping microcontroller runs while the light is off.
  2. **Over-discharge:** latched low-voltage cut-off that also stops the electronics' own drain.
  3. **Telemetry:** pack voltage and percentage in Home Assistant.
  4. **Fades:** smooth, gamma-corrected fades with Home Assistant transition times.

---

## 2. Design choices

Nothing has run on hardware yet, so the reasons below are calculation, not measurement.

| Choice                                                                                                      | Reason                                                                                                                                                                                                                                                                                                 |
| ----------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| The microcontroller dims the strip itself (low-side PWM MOSFET); there is no separate Zigbee LED controller | One device and one HA entity, nothing that has to stay awake as a router, no controller boot delay. Latency is the poll interval                                                                                                                                                                       |
| Q1 and Q2 switch the pack to the BEC                                                                        | The mBEC12S draws up to 5 mA with no load (Matek's figure): 120 mW at 24 V, about forty times the rest of the standby draw. Left on, it would cost up to a third of the runtime at 1 h/day. With the switch, only the sleeping MCU, the buck and the divider draw from the pack while the light is off |
| U2 is a **Pololu D24V7F3**                                                                                  | Under 10 µA with no load over most of its input range. A regulator that idles at 1 mA would be the biggest standby load                                                                                                                                                                                |
| **F1 is a 2 A axial PCB fuse** (Littelfuse, 125 V), soldered in, and not a glass fuse                       | A shorted 6S pack can deliver well over 100 A. Littelfuse's Pico II 251 type breaks 300 A at its rated DC voltage. Glass 5x20 fuses are specified to break about 35 A at 250 V AC and carry no DC rating                                                                                               |
| **JP1**, a jumper between the buck output and the 3V3 pin                                                   | With JP1 open, USB logging is safe while the pack powers the BEC and strip. It is also the place to measure the MCU current on its own                                                                                                                                                                 |
| **C2 = 100 µF / 63 V** and **D1, a 30 V 1 W zener**, both across the buck input                             | Plug-in ringing can approach the D24V7F3's 36 V limit. The electrolytic damps it and the zener clamps what is left                                                                                                                                                                                     |
| **R1, R2 = 47 kΩ**                                                                                          | The 2N7000 is only guaranteed to conduct 1 mA with up to 3.0 V on its gate. At 47 kΩ Q2 sinks 0.27 mA on a full pack                                                                                                                                                                                   |
| **C3 = 100 nF** across R1 (Q1 gate to source), optional                                                     | Stops Q1 turning on briefly when the pack is plugged in, and gives the BEC a 2 ms soft start                                                                                                                                                                                                           |
| **C4 = 1000 µF / 16 V** across the BEC output (already fitted), **C5 = 220 µF** on 3V3                      | C4 cuts ripple and audible whine at 4.9 kHz PWM. C5 holds 3V3 up when the radio wakes                                                                                                                                                                                                                  |
| **R6 = 100 Ω to start**, tuned on the bench together with `DIMMER_MIN_DUTY`                                 | The IRLZ44N gate takes about 0.25 µs to reach its threshold, longer than the 0.2 µs minimum pulse, so the lowest levels stay dark until one of the two is adjusted                                                                                                                                     |
| Q3 is an **IRLZ44N**                                                                                        | Logic-level TO-220 part that is stocked in the Netherlands. Bring-up step 5 checks it at 3.3 V gate drive                                                                                                                                                                                              |
| Battery divider 1 MΩ / 100 kΩ with **100 nF parallel** to the 100 kΩ                                        | 23 µA from a full pack and 2.29 V at the ADC pin. The capacitor gives the ADC a steady source to sample                                                                                                                                                                                                |
| The cut-off latches, deep-sleeps the MCU and re-checks hourly                                               | Switching off only the BEC would leave the electronics draining a pack that is already empty                                                                                                                                                                                                           |
| Cut-off at **19.5 V** (3.25 V/cell) and **no BMS**                                                          | The pack reading cannot see one weak cell, so the cut-off leaves a margin for cell mismatch. The pack is balance-charged every time. A BMS would add its own standby draw (section 10)                                                                                                                 |

---

## 3. How It Works

- **Power gating:** a high-side P-MOSFET (`IRF9540N`), driven through an N-MOSFET (`2N7000`), connects the pack to the BEC only while the light is on or fading.
- **Dimming:** a logic-level N-MOSFET (`IRLZ44N`) switches the strip's negative lead with 14-bit PWM at ~4.9 kHz. Brightness follows a CIE 1931 lightness curve. Every change fades, and Home Assistant transition times are honoured.
- **Sleepy Zigbee end device:** with the light off, the MCU light-sleeps with the radio off and polls its parent every 3 s, so commands arrive within ~3 s. With the light on it polls every 250 ms and does not sleep. The ESP32 then uses ~0.1 W, about 2 % of the strip.
- **Battery telemetry:** a `1 MΩ / 100 kΩ` divider feeds the ADC. Voltage and percentage are reported through the standard Power Configuration cluster (0.2 V or 2 % change, or every 30 min).
- **Low-voltage cut-off:** three consecutive readings below **19.5 V** (3.25 V/cell, set for a pack without a BMS) switch the light off (2 s fade-out, HA gets "off" and 0 %). The MCU then deep-sleeps and wakes hourly. It only resumes once the pack reads **≥ 21.0 V** (i.e. after charging) or the pack has been unplugged.

---

## 4. Bill of Materials (availability checked 24 Dec 2026)

"Fit first" is the value to solder in. The spare values are bought in the same order, so a bench result does not mean a second order. Quantities include spares.

| Ref       | Fit first                                                                    |       Qty       | Spare values, same order                                                                                                                                                                                   | Source         | Price each | Stock at check     |
| :-------- | :--------------------------------------------------------------------------- | :-------------: | :--------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | :------------- | :--------- | :----------------- |
| U1        | **Seeed XIAO ESP32-C6**                                                      |        2        |                                                                                                                                                                                                            | Kamami         | zł31.92    | 381                |
| U1 (alt.) | **ESP32-H2 SuperMini**                                                       |                 | Not ordered                                                                                                                                                                                                | Tinytronics    | €6.25      | in stock on 25 Dec |
| U2        | **Pololu D24V7F3** 3.3 V 600 mA buck, 4 to 36 V in                           |        2        | Pololu D45V5F3 (65 V in, idles at up to 0.2 mA) at Vanallesenmeer, €7.95, 1 in stock. Hi-Link HLK-K7803-500R3 (36 V in, idles at 0.2 mA typical and 1.5 mA maximum) at Tinytronics, €3.00. Neither ordered | Kamami         | zł18.41    | 5                  |
| Q1        | **IRF9540N** P-MOSFET, TO-220 (listed as IRF9540)                            |        2        | FQP27P06 ×2, €1.25                                                                                                                                                                                         | Vanallesenmeer | €1.85      | 10                 |
| Q2        | **2N7000** N-MOSFET, TO-92                                                   |        5        | BC547 ×5, €0.07 (needs a 22 kΩ base resistor)                                                                                                                                                              | Vanallesenmeer | €0.14      | 405                |
| Q3        | **IRLZ44N** logic-level N-MOSFET, TO-220                                     |        2        | IRLZ34N ×2 and IRLZ24N ×2, €0.65 each                                                                                                                                                                      | Vanallesenmeer | €0.55      | 47                 |
| R1, R2    | 47 kΩ, 1 % metal film                                                        |        6        | 22 kΩ ×4, €0.09, as the base resistor for a BC547                                                                                                                                                          | Vanallesenmeer | €0.09      | 191                |
| R3        | 10 kΩ, 1 %, 1 W                                                              |        6        |                                                                                                                                                                                                            | Vanallesenmeer | €0.09      | 713                |
| R4        | 1 MΩ, 1 % metal film                                                         |        4        |                                                                                                                                                                                                            | Vanallesenmeer | €0.09      | 204                |
| R5        | 100 kΩ, 1 % metal film                                                       |        4        |                                                                                                                                                                                                            | Vanallesenmeer | €0.09      | 10                 |
| R6        | 100 Ω, 1 % metal film                                                        |        4        | 68 Ω, 33 Ω and 220 Ω, ×4 each                                                                                                                                                                              | Vanallesenmeer | €0.09      | 86                 |
| R7        | 100 kΩ, 5 %, 1/4 W                                                           |        4        |                                                                                                                                                                                                            | Vanallesenmeer | €0.08      | 6000               |
| C1        | 100 nF ceramic, 50 V                                                         |        5        | The spares of the five go in parallel with C1 if the reading jitters                                                                                                                                       | Vanallesenmeer | €0.12      | 222                |
| C2        | 100 µF electrolytic, 63 V                                                    |        2        |                                                                                                                                                                                                            | Vanallesenmeer | €0.20      | 815                |
| C3 (opt.) | 100 nF ceramic, 50 V                                                         | from the C1 lot |                                                                                                                                                                                                            | Vanallesenmeer |            |                    |
| C4        | 1000 µF electrolytic, 16 V, already across the BEC output                    |        1        | 220 µF 35 V from the C5 lot                                                                                                                                                                                | (existing)     |            |                    |
| C5        | 220 µF electrolytic, 35 V                                                    |        3        | Two of the three are spares: add one beside C5 or C4 if a bench check asks for more                                                                                                                        | Vanallesenmeer | €0.12      | 963                |
| D1        | Zener diode, 30 V, 1 W                                                       |        3        | Zener 33 V 1 W (1N4752) ×2, €0.12                                                                                                                                                                          | Vanallesenmeer | €0.07      | 14                 |
| F1        | Littelfuse axial PCB fuse, 2 A 125 V                                         |        3        | The same fuse in 3 A ×2, €0.45 (36 in stock on 25 Dec)                                                                                                                                                     | Vanallesenmeer | €0.45      | 71                 |
| JP1       | 2-pin header and jumper cap                                                  |        1        |                                                                                                                                                                                                            | (at home)      |            |                    |
|           | Perfboard (_experimenteerprint_) 5x7 cm, double-sided                        |        1        | 7x9 cm ×1, €0.95                                                                                                                                                                                           | Vanallesenmeer | €0.85      | 101                |
|           | Resistor kit, 400 pieces, 10 Ω to 1 MΩ                                       |        1        | Catch-all for values not foreseen here                                                                                                                                                                     | Vanallesenmeer | €4.35      | 43                 |
|           | XT60 male connector, pin headers, screw terminals, hook-up wire, heat shrink |                 |                                                                                                                                                                                                            | (at home)      |            |                    |
| U3        | Mateksys mBEC12S, set to 12 V                                                |        1        |                                                                                                                                                                                                            | (existing)     |            |                    |

_Prices and stock were read live from the shops' pages on 24 Dec 2026, except the ESP32-H2 SuperMini and the 3 A fuse (25 Dec). The shop lists Q1 as IRF9540 (0.2 Ω); the N version is 0.117 Ω and either works here. The fuse listing does not name the Littelfuse series. The photo and the values on offer (62 mA to 4 A, all 125 V) match the Pico II 251 type, which breaks 300 A DC, but check the datasheet attached to the product page. The exact values in the resistor kit were not checked._

**Order plan:** two orders. No shop that sells to private buyers in the Netherlands stocks the Pololu regulator, a Zigbee-capable board and loose through-hole MOSFETs together.

- **Order A, Vanallesenmeer.nl** (Hengelo, ships by PostNL): every discrete part, €25.08 including the spare values. A letterbox packet is free above €25; a parcel costs €5.95 below €65.
- **Order B, Kamami.pl:** two XIAO ESP32-C6 boards and two D24V7F3 regulators, zł100.66, plus FedEx to the Netherlands at about €6.70 before tax (3 to 7 working days).

Shops that fell away on 24 Dec 2026: Botland (business accounts with a VAT ID only), Kiwi (XIAO ESP32-C6 out of stock, no regulator), Vanallesenmeer for the regulator (listed at €4.95, none in stock), TME, DigiKey and Mouser (no D24V7F3).

Tinytronics, checked 25 Dec 2026, cannot be the single shop either: the XIAO ESP32-C6 (€8.25) is on a 2 to 4 week back order, it sells no Pololu regulator and no IRF9540, and its zener set is out of stock. In stock there: the ESP32-H2 SuperMini (€6.25), IRLZ44N (€2.00), IRLZ34N (€1.50), 2N7000 (€0.50), the IRF4905 P-MOSFET (€1.50, usable as Q1) and the Hi-Link regulator above. With the Hi-Link in place of the Pololu the standby draw more than doubles at its typical figure, which costs about 2 % of runtime at 1 h/day, and it could cost about 14 % at its maximum figure.

**Choosing the board:**

- **XIAO ESP32-C6:** known-good low-power board (no USB-UART bridge, ~15 µA deep sleep). It has an antenna RF switch that the firmware sets up.
- **ESP32-H2 SuperMini:** the H2 is 802.15.4-only and generally lower power and more reliable for Zigbee. It's a generic board, though: it has a WS2812 LED on GPIO8 that can draw around half a milliamp even when dark, and possibly a power LED. Measure the sleep current and remove the LEDs if needed.

---

## 5. Wiring

### 5.1 Power switch, battery sensing, MCU supply

```text
 BAT+ ──[F1 2 A]──┬─────────────┬─────────────────┬──────────────────┐
                  │             │                 │                  │
               [R4 1M]       [R1 47k]||[C3 100n]  │ S                │ VIN  (+ C2 100µF/63V and D1 30 V zener to GND)
                  │             │             ┌───┴────┐      ┌──────┴──────┐
 MCU ADC ◄────────┤             ├──────── G ──┤   Q1   │      │ 3.3 V buck  │
                  │             │             │IRF9540N│      │ D24V7F3     │
           ┌──────┴──────┐   [R2 47k]         └───┬────┘      └──┬───────┬──┘
       [R5 100k]    [C1 100nF]  │                 │ D            │ GND   │ VOUT
           └──────┬──────┘      │                 └──► BEC IN+   │       └──[JP1]──► MCU 3V3 pin  (+ C5 220µF to GND)
                  │             │ D                              │
                 GND        ┌───┴────┐                          GND
                            │   Q2   │
 MCU BEC_EN ──────┬──── G ──┤ 2N7000 │
                  │         └───┬────┘
               [R3 10k]         │ S
                  │             │
                 GND           GND
```

### 5.2 Light output

```text
 BEC OUT+ (12 V) ─────────────────────────────────────► LED strip +
 BEC OUT− / GND ──► GND (common with BAT−; the strip − does NOT go here)
 C4 1000µF/16V ─── from BEC OUT+ to GND, at the strip terminal

 LED strip − ─────────────────────────────────────┐
                                                  │ D
                                              ┌───┴────┐
 MCU PWM ──[R6 100Ω]────┬────────────── G ────┤   Q3   │
                        │                     │IRLZ44N │
                    [R7 100k]                 └───┬────┘
                        │                         │ S
                       GND                       GND
```

### 5.3 MCU pins

| Signal            | XIAO ESP32-C6 | ESP32-H2 SuperMini |
| ----------------- | ------------- | ------------------ |
| MCU ADC (divider) | D0 / GPIO0    | GPIO1              |
| MCU BEC_EN        | D1 / GPIO1    | GPIO10             |
| MCU PWM           | D2 / GPIO2    | GPIO11             |
| MCU 3V3 pin       | 3V3           | 3V3                |
| GND               | GND           | GND                |

### 5.4 Connection notes

1. **One ground:** BAT−, buck GND, BEC GND, Q2 and Q3 sources, R3, R5, R7, C1, C2, C4, C5, the anode of D1 and the MCU GND are all one net. Return R5 and C1 to the MCU GND pin, away from the strip current path, so the battery reading does not move when the light is on.
2. **3.3 V input:** feed the buck output through **JP1** into the board's **3V3** pin (never 5V or BAT). With JP1 closed, **never connect USB while the pack is connected**: the board's own regulator and the buck would both drive 3V3. With JP1 open that conflict is gone, so USB can power the MCU for flashing and serial logging while the pack feeds the BEC and strip. Close JP1 only with USB unplugged.
3. **Q1 gate:** R1 (pull-up to BAT+) and R2 (series to Q2 drain) form a divider, so V_GS = −BAT/2: −12.6 V on a full pack and −9 V on an empty one. Both are within the IRF9540N's ±20 V and enough to switch it fully on at this current. At 47 kΩ each, Q2 only has to sink 0.27 mA, which leaves a 2N7000 plenty of margin from a 3.3 V gate. C3 (optional, 100 nF across R1) keeps Q1 off while the pack is plugged in and slows switch-on to about 2 ms.
4. **Boot safety:** R3 keeps Q2 (and so the BEC) off while the MCU boots, resets or sleeps. R7 does the same for Q3.
5. **C2 and D1** damp and clamp the voltage spike when the pack is plugged in through the XT60. The D24V7F3 is destroyed above 36 V. Fit both within a centimetre or two of the buck's VIN and GND pins. D1's banded end (cathode) goes to BAT+.
6. **C4 and C5:** C4 is the 1000 µF / 16 V capacitor that is already across the BEC output, with its plus lead on BEC OUT+. The closer it sits to the strip terminal, the better. The BEC charges it from empty at every switch-on, and the mBEC12S limits its output current and retries when it is exceeded, so the start can take a few tries. If the light ever flickers as it comes on, raise `DIMMER_BEC_SETTLE_MS` from 50 to 100. It also holds the 12 V rail up for a while after the light goes off, which is harmless. C5 sits at the MCU's 3V3 and GND pins.
7. **F1:** the axial fuse is soldered into the BAT+ lead on the board. It is very fast-acting: by the Pico II 251 datasheet the 2 A part melts at about 0.4 A²s. If it opens when the light switches on, fit C3. If it still opens, fit the 3 A fuse of the same type, which takes about three times the surge. Never substitute a glass fuse: it cannot break the pack's short-circuit current.
8. **R6 and the lowest brightness:** if the first levels stay dark, raise `DIMMER_MIN_DUTY` (try 40 to 80), then lower R6 (68, then 33 Ω), then swap Q3 for an IRLZ34N or IRLZ24N. Put R6 and R7 close to the gate of Q3.
9. **Pinouts:** IRF9540N, FQP27P06, IRLZ44N, IRLZ34N and IRLZ24N are all G-D-S (TO-220, leads down, text facing you). 2N7000 is S-G-D and BC547 is C-B-E (flat face towards you). Check against your parts' datasheets.
10. **Heat:** at ≤ 1.2 A none of the MOSFETs needs a heatsink.

---

## 6. Firmware

ESP-IDF v5.5.6 + esp-zigbee-lib 2.1.1 project `zigbee_led_dimmer` (see its README). It builds for both `esp32c6` and `esp32h2`.

- **Zigbee device:** dimmable light (On/Off + Level) + Power Configuration (battery voltage and %). Basic cluster reports manufacturer `DIY`, model `zb-led-dimmer`, power source _battery_.
- **Fades:** 10 ms fade loop in perceptual level space. Minimum 300 ms fade on any change, 500 ms for plain on, 800 ms for plain off, longer when HA asks for a transition. All tunable in `menuconfig`.
- **Pairing:** a factory-new device joins any open network. Factory reset: press RESET, release, then hold BOOT for 3 s within 2 s.
- **Calibration:** set `BATT_DIVIDER_RATIO_X10000` once against a multimeter.

---

## 7. Home Assistant notes

- **ZHA** exposes a light and a battery sensor from the standard clusters.
- **Zigbee2MQTT** treats an unknown model as unsupported and builds a definition from its clusters. If an entity is missing, a small external converter is needed.
- Set `transition` (Z2M device option or per service call) for slower fades.
- Add an automation that warns when the pack voltage drops below **21.0 V** (3.5 V/cell), so you can charge before the cut-off. By the firmware's charge table that leaves roughly three hours of light before the 19.5 V cut-off.
- Pair the device while the Zigbee LED controller it replaces is unpowered, so its parent is a mains-powered router.

---

## 8. Runtime estimates

| Use               | Off-the-shelf Zigbee LED controller (always on) | This design                                   |
| ----------------- | ----------------------------------------------- | --------------------------------------------- |
| 1 h/day           | ~7.5 days                                       | ~20 days                                      |
| 2 h/day           | ~5.5 days                                       | ~10 days                                      |
| Never switched on | ~12 days                                        | months (limited by the pack's self-discharge) |

_Assumes 100 Wh usable (six 5,300 mAh cells at 3.7 V nominal, 85 % usable; about 3 % less if the cells are rated at 3.6 V; the 19.5 V cut-off leaves a few per cent in the cells, which the 85 % allows for), ~4.95 W while lit (strip + BEC + awake MCU), ~3 mW standby (MCU light-sleeping at ~0.1 to 0.3 mA on 3.3 V, buck < 10 µA, divider ~20 µA). The standby figure is an estimate: measure it on the bench._

---

## 9. Bring-up checklist

Every step needs only a multimeter. `docs/schematic-and-order.html` has a table of which spare part to reach for when a check is off.

1. Check the wiring with no power applied: no continuity BAT+ to GND. Check the polarity of D1 (band to BAT+) and of C2, C4 and C5.
2. Flash the MCU over USB before it goes on the board, or with JP1 open.
3. First power: bench supply at 20 V (limit 50 mA), MCU out of its socket, JP1 open. The current should be close to zero. Measure the buck output: 3.17 to 3.43 V.
4. Supply off, close JP1, fit the MCU. Supply at 24 V (limit ~0.5 A), strip disconnected. Pair, then switch the light on: the BEC output reads 12 V and Q1 gate to source reads about half the supply voltage. Switch it off: the BEC input (Q1 drain) drops from the supply voltage to 12 V or less. The BEC output itself only decays slowly, because C4 holds it up, so do not wait for it to reach 0 V.
5. Connect the strip and raise the limit to 1.5 A. Check the fades and that level 1 is just visible (`DIMMER_MIN_DUTY` first, then R6: see 5.4 note 8). At full brightness, Q1 source to drain should stay under 0.2 V and Q3 drain to source under 0.1 V.
6. Measure the sleep current with the light off (target ~0.1 to 0.3 mA at 24 V). Open JP1 to see the MCU's share.
7. Test the cut-off: supply at 19.3 V → light fades out, device sleeps. 20.5 V → stays off. 21.5 V → recovers at the next wake. Use a 5 min re-check interval while testing.
8. Calibrate the divider. Then connect the pack via F1.

---

## 10. Open points

- **Not yet run on hardware:** the firmware compiles for both chips, and the fade logic is host-tested. The light-sleep current, the poll interval behaviour and Z2M's generated definition still need checking on the bench.
- **Pack protection:** the pack has no BMS. Three things stand in for it: the 19.5 V cut-off (3.25 V/cell on average), a balance charge every time, and F1. A pack-level reading cannot see one weak cell, so look at the per-cell voltages the charger shows when you plug in. As a rule of thumb, a cell more than about 0.1 V below the others means the pack needs attention before it goes back into use. A sudden drop of 3 to 4 V in the reported pack voltage, or a much shorter runtime than usual, means a cell has failed. The balance plug's taps are not fused: keep the plug capped.
- **Max brightness:** `DIMMER_MAX_DUTY` can cap the strip below 14 W if you never need full brightness. That protects the pack and stretches runtime.
- **Fuse series:** the shop listing for F1 does not name the Littelfuse series. Confirm from its datasheet that it is DC rated before relying on it. The pack has no BMS, so F1 is the only short-circuit protection, and it only covers faults behind it: keep the lead from the pack to F1 short and well insulated.
- **PWM frequency range:** `DIMMER_PWM_FREQ_HZ` accepts up to 20000 in Kconfig, but `main/dimmer.c` fixes the timer at 14 bits, which only fits up to about 4.88 kHz on the C6's 80 MHz clock. Going higher needs a lower resolution in the code.
- **Q3 at 3.3 V gate drive:** the IRLZ44N is specified from 4 V upwards. Typical parts are fine at 1.2 A; bring-up step 5 checks it.
- **Antenna:** the XIAO's on-board antenna may be weak inside an enclosure. An external antenna needs a firmware change to the RF switch pins.

---

## 11. Alternative design: 3S2P pack, direct drive

_Not chosen: the build is the 6S design above. The same parts order covers this variant, because it uses a subset of the parts. What differs is the pack: how the cells are joined and charged. All figures here are estimates; nothing was measured._

The six cells wired as 3S2P give 9.75 to 12.6 V between cut-off and full charge, which can drive the 12 V strip directly through Q3. The BEC and the whole high-side switch then go.

|                 | 6S with BEC (chosen)                     | 3S2P direct drive                                                                                                                                                                                          |
| --------------- | ---------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Parts           | As section 4                             | No U3, Q1, Q2, R1, R2, R3, C3, C4 or D1: nine parts fewer                                                                                                                                                  |
| Strip voltage   | Regulated 12 V                           | Pack voltage, 9.75 to 12.6 V                                                                                                                                                                               |
| Brightness      | Constant over the whole discharge        | Follows the pack unless the firmware scales the duty by the measured voltage. Full 14 W only on a fresh charge. The usual dimmed level should just hold down to the cut-off, depending on the strip's LEDs |
| Runtime         | Baseline (section 8)                     | Estimated 15 to 30 % longer: no BEC conversion loss (probably 8 to 15 %; Matek publishes no efficiency figure), and the strip's resistors waste less at an average of 11 V                                 |
| Plug-in spike   | C2 and D1 protect U2                     | Far below U2's 36 V limit, so D1 is not needed                                                                                                                                                             |
| Battery divider | 1 MΩ / 100 kΩ, 1.77 to 2.29 V at the pin | Can stay as it is: 0.89 to 1.15 V at the pin                                                                                                                                                               |
| Firmware        | As it is                                 | `BATT_CELLS` = 3, cut-off 9750 mV and recovery about 10500 mV in menuconfig, `DIMMER_MAX_DUTY` capped at full charge, plus new duty compensation                                                           |
| Pack            | No BMS, 6S balance charge to 25.2 V      | No BMS, 3S balance charge to 12.6 V. The two cells of each parallel pair must be at the same voltage before they are joined                                                                                |

Three bench measurements would turn the estimate into a number. All of them can be done with the BEC, the strip, the bench supply and a multimeter:

1. BEC alone on 24 V with nothing connected: its idle current (Matek states under 5 mA).
2. BEC feeding the strip at full brightness: voltage and current at its input and at its output.
3. Strip straight on the supply from 9.5 to 12.6 V in 0.5 V steps: the current at each step, and the voltage at which it looks like the usual brightness.
