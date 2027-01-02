# Perfboard layout (KiCad)

The layout of the dimmer on the 5 x 7 cm perfboard, as a KiCad 10 project, so that the build can be tried on screen before anything is soldered. Open `dimmer.kicad_pro` in KiCad. The KiCad files are the source: the layout is changed in KiCad.

It is a draft. KiCad's checks pass, but the board has not been built. "Check before soldering" says what was measured on the real parts, and "Soldering order" is the build sequence.

## Files

| File | Contents |
|---|---|
| `dimmer.kicad_pro`, `.kicad_sch`, `.kicad_pcb` | The project, the schematic and the board |
| `dimmer.kicad_sym`, `dimmer.pretty/` | The symbols and footprints the two use |
| `sym-lib-table`, `fp-lib-table` | Tell KiCad where those two libraries are |
| `dimmer.kicad_dru` | One design rule of the project's own, for the unfused wire (see "Checks") |

## Reading the board

The board is drawn from the component side, with column A on the left and row 0 at the top. Columns are lettered A to X, as printed on the perfboard. Rows are numbered 0 to 17 from the top; the perfboard prints no row numbers, so count them from that edge. A hole is written (column, row), as in (J, 5); never J5, which would read as a part. The holes and their labels are on the layer User.Drawings, and a short legend is on User.Comments.

All wires go on the solder side. KiCad's two copper layers only tell the two kinds of wire apart:

- **B.Cu (blue in KiCad)**: bare wire or a solder bridge. It is soldered to every hole it passes.
- **F.Cu (red in KiCad)**: insulated wire, soldered at its two ends only. It may cross bare wire.
- **A via**: an insulated wire soldered onto a bare one at a hole with no part in it.

There are four insulated wires:

| Net | From | To | Why insulated |
|---|---|---|---|
| GND | the joint at (E, 10) | the joint at (E, 1) | Joins the ground run of the BEC terminals and the MOSFETs (row 10) to the pack's minus (row 1), across the Q1 wires |
| GND | C2 minus (J, 6) | the joint at (I, 1) | Crosses the fused battery wire on row 3 |
| BEC_EN | U1 D1 (O, 3) | R3 (J, 16) | Crosses the battery divider's wire and the fused battery wire |
| PWM | U1 D2 (O, 4) | R6 (I, 16) | Crosses the battery divider's wire |

The first of these carries the pack's return current, about 1 A with the strip at full brightness. So do the bare wires between the terminals, the fuse, Q1 and Q3, and the two ground runs: use wire for them, not solder bridges alone.

The screw terminals sit on the left edge, in this order from the top: pack minus, pack plus, BEC input plus, BEC input minus, BEC output minus, BEC output plus, strip plus, strip minus.

The holes beside the wire from the pack's plus terminal to the fuse stay empty: that wire is not fused.

The XIAO sits with its USB socket at the top edge, so a cable plugs in from outside the board. Its antenna points into the board. The area below it, marked "antenna: keep clear", has no parts and no wires, on either side: keep it that way when adding anything.

The BEC and C4 (1000 µF, across the BEC's output) are not on the board.

## Checks

In KiCad, run both after every change:

- Schematic editor: Inspect, Electrical Rules Checker.
- Board editor: Inspect, Design Rules Checker, with "Test for parity between PCB and schematic" ticked.

Or from a terminal, in the repository's folder (`kicad-cli` comes with KiCad):

```bash
/Applications/KiCad/KiCad.app/Contents/MacOS/kicad-cli sch erc --severity-all -o kicad/build/erc.rpt kicad/dimmer.kicad_sch
```

```bash
/Applications/KiCad/KiCad.app/Contents/MacOS/kicad-cli pcb drc --severity-all --schematic-parity --all-track-errors -o kicad/build/drc.rpt kicad/dimmer.kicad_pcb
```

Each prints how many findings it has and writes them to the report file.

Together they find: a pin that is not wired as in the schematic, a missing wire, two nets that touch, two insulated wires that cross, a wire or a lead in the antenna area, two parts that overlap, a part that is on the board but not in the schematic or the other way round, and anything in a hole next to the unfused battery wire (the rule in `dimmer.kicad_dru`). The checks for a printed legend and for solder mask are switched off in the project: a perfboard has neither.

The result to expect: no findings on the schematic, and on the board no errors and these two warnings. Both are "PTH inside courtyard", which means a lead right at the edge of another part's outline.

| Warning | What it is | What to do |
|---|---|---|
| Q2 pad 1, R3 | Q2's source lead stands against the side of R3 | Nothing: on the real parts, Q2 fits beside R3 |
| D1 pad 1, U2 | D1's cathode lead comes up at the end of the regulator | Nothing, as long as the regulator sits on its pin header, clear of the board |

## Check before soldering

Measured on the real parts:

- The perfboard has 24 holes by 18, as drawn.
- The regulator's pins run VOUT, GND, VIN from the top with its parts facing up, as drawn: U2 lies over columns H to L with its pin row in column L.
- C2 and C5 are 8 mm cans, and share a footprint. C1 and C3 are the same part, with leads 2.54 mm apart, and share one too.
- There is no socket for the XIAO. It is soldered in on the pin headers that came with it, so it stays on the board: solder it last, after the checks in "Soldering order". The headers hold it clear of the board, which it needs: the perfboard is double-sided, and the XIAO has bare pads on its underside. The same goes for the regulator.
- R3 is 11 mm long, as drawn, and Q2 fits beside it (the first warning above).

When soldering, mind the pin order of the MOSFETs. Q1 and Q3 (TO-220) are G, D, S seen from the printed front, and stand with their metal tabs towards the terminals. Q2 (2N7000) is S, G, D seen from the flat face, which points to the top of the board.

## Soldering order

All the parts go in first, then the wire in three groups with a power check after each, and the XIAO last. "Bring-up", the section after this one, takes the finished board from its first boot to the pack.

- **Parts before wire**, because a bare wire soldered across a hole fills it, and a lead will not go in afterwards.
- **Wire in groups**, because a fault then shows up while only the last few wires can be the cause.
- **The XIAO last**, because it cannot come off again.

The drawing is seen from the component side. Turned over for soldering, left and right swap: go by the printed letters, and mark row 0 on the solder side. In KiCad's board editor, View, Flip Board View shows the board from the solder side.

### Before the first joint

- **Tell R4 and R5 apart.** Measure the resistance of each loose resistor, a probe on each lead: R4 reads about 1 MΩ on the meter's 2 MΩ range, R5 about 100 kΩ on its 200 kΩ range. Keep fingers off the leads of the 1 MΩ one, because skin in parallel pulls the reading down. The check only has to catch a swap: swapped, they would put most of the pack voltage on the ADC pin.
- **Make a limiter for the power checks.** The bench supply cannot limit its current below 1 A, which is enough to overheat a part that is in the wrong way round. Solder the three spare 100 Ω 0.5 W resistors, the R6 type (brown, black, black, black, brown), end to end: 300 Ω. In the supply's plus lead this chain holds any fault to under 70 mA, and every power check before the XIAO goes on is made through it.
- **The multimeter reads about 1.4 % low.** Against the bench supply's own display it showed 19.60 V at 19.9 V and 11.81 V at 11.97 V (1 Jan 2027). That is 0.05 V at 3.3 V and 0.17 V at 12 V, which no check here minds: read them straight off the meter. Only the calibration of the battery reading needs an exact figure, and it takes the supply's display as the reference.

### 1. Parts

With the board in a clamp the order does not matter; lying on the bench, start with the lowest parts. Leave the leads long until the wire is on: a lead bent flat along its run saves a joint. A part with nothing under "Mind" goes in either way round.

| Ref | Part | Holes | Mind |
|---|---|---|---|
| R1 | Resistor, 47 kΩ, 1 %, 0.5 W metal film | (G, 4) and (G, 8) | |
| R2 | Resistor, 47 kΩ, 1 %, 0.5 W metal film | (G, 9) and (G, 13) | |
| R3 | Resistor, 10 kΩ, 1 %, 1 W, 11 mm long | (J, 10) and (J, 16) | |
| R4 | Resistor, 1 MΩ, 1 %, 0.5 W metal film | (J, 8) and (N, 8) | |
| R5 | Resistor, 100 kΩ, 1 %, 0.5 W metal film | (M, 2) and (M, 6) | The 1 % one of the two 100 kΩ types |
| R6 | Resistor, 100 Ω, 1 %, 0.5 W metal film | (E, 16) and (I, 16) | |
| R7 | Resistor, 100 kΩ, 5 %, 0.25 W | (F, 10) and (F, 14) | The 5 % one of the two 100 kΩ types |
| D1 | Zener diode, 30 V, 1 W | (G, 2) and (D, 2) | The band end in (G, 2) |
| F1 | Littelfuse axial fuse, 2 A, 125 V | (C, 3) and (G, 3) | |
| C1 | Ceramic capacitor, 100 nF, 50 V, leads 2.54 mm apart | (N, 1) and (N, 2) | Either way round |
| C3 | Ceramic capacitor, 100 nF, 50 V, leads 2.54 mm apart | (F, 5) and (F, 6) | Either way round |
| Q2 | 2N7000, N-channel MOSFET, TO-92 | (G, 14), (H, 14) and (I, 14) | Flat face towards row 0: the drain in (G, 14), the gate in (H, 14), the source in (I, 14) |
| JP1 | Pin header, 2 pins, 2.54 mm, with a jumper cap | (W, 0) and (X, 0) | Leave the cap off |
| U2 | Pololu D24V7F3, 3.3 V 600 mA step-down regulator, 4 to 36 V in, on a 3-pin header | (L, 0), (L, 1) and (L, 2) | Lying over columns H to L with its parts up: VOUT in (L, 0), GND in (L, 1), VIN in (L, 2) |
| U1 | Seeed Studio XIAO ESP32-C6, on its two 7-pin headers | (O, 2) to (O, 8) and (U, 2) to (U, 8) | The pin strips only, see below |
| J1 | Screw terminal, 2-way, 5.08 mm | (A, 1) and (A, 3) | For the pack: the pack minus in (A, 1), the pack plus in (A, 3) |
| J2 | Screw terminal, 2-way, 5.08 mm | (A, 5) and (A, 7) | For the BEC's input: the BEC input plus in (A, 5), the BEC input minus in (A, 7) |
| J3 | Screw terminal, 2-way, 5.08 mm | (A, 9) and (A, 11) | For the BEC's output: the BEC output minus in (A, 9), the BEC output plus in (A, 11) |
| J4 | Screw terminal, 2-way, 5.08 mm | (A, 13) and (A, 15) | For the strip: the strip plus in (A, 13), the strip minus in (A, 15) |
| Q1 | IRF9540N, P-channel MOSFET, TO-220 | (D, 5), (D, 6) and (D, 7) | Metal tab towards the terminals: the source in (D, 5), the drain in (D, 6), the gate in (D, 7) |
| Q3 | IRLZ44N, logic-level N-channel MOSFET, TO-220 | (D, 12), (D, 13) and (D, 14) | Metal tab towards the terminals: the source in (D, 12), the drain in (D, 13), the gate in (D, 14) |
| C2 | Electrolytic capacitor, 100 µF, 63 V, 8 mm can | (J, 5) and (J, 6) | The plus in (J, 5), the minus in (J, 6); the stripe marks minus |
| C5 | Electrolytic capacitor, 220 µF, 35 V, 8 mm can | (X, 3) and (W, 3) | The plus in (X, 3), the minus in (W, 3); the stripe marks minus |

Notes on single parts:

- **Q1** may be marked IRF9540, without the N. Either works here.
- **The terminals** all stand with their wire openings towards the board's edge.
- **U1:** rest the XIAO on its two pin strips as a jig while the strips are soldered to the perfboard, then lift it off again. The wires go to the pins, and the checks probe them, before the XIAO itself is soldered on. It will sit with its USB socket towards row 0, which puts D0 in (O, 2) and 5V in (U, 2).
- **U2** sits on its header the same way, clear of the board, and is soldered on straight away.

The resistors carry their value in colour bands, which are easy to misread on a small body. Measure each one before it goes in. Five-band 1 % parts are marked like this:

| Value | Bands | Goes in |
|---|---|---|
| 100 Ω, 1 % | Brown, black, black, black, brown | R6 |
| 10 kΩ, 1 % | Brown, black, black, red, brown | R3, the large one |
| 47 kΩ, 1 % | Yellow, violet, black, red, brown | R1 and R2 |
| 100 kΩ, 1 % | Brown, black, black, orange, brown | R5 |
| 100 kΩ, 5 % | Brown, black, yellow, gold (four bands) | R7 |
| 1 MΩ, 1 % | Brown, black, black, yellow, brown | R4 |

R5 takes the 1 % one of the two 100 kΩ types, because it sets the battery reading. The ceramic capacitors are marked 104.

Not on the board: the BEC (Mateksys mBEC12S, set to 12 V) with C4 (electrolytic capacitor, 1000 µF, 16 V) across its output, the pack's lead with its XT60 plug, and the strip. They go on the terminals during bring-up, after the XIAO is on.

### 2. Wire

All the wire goes on the solder side, and comes in two kinds:

- **Bare wire** is soldered at every hole it passes. Use solid tinned wire of about 0.6 to 0.8 mm, or clipped resistor leads for the short pieces.
- **Insulated wire** goes on after the bare wire of its group, lies over it, and is soldered at its two ends only. Solid hook-up wire of 22 AWG does.
- **A joint** is a hole with no part in it, where the end of an insulated wire is soldered onto a bare one.

These wires carry about 1 A with the strip at full brightness, so make them of wire, not of solder bridges alone: pack plus, the fused battery wire to the switch, BEC input, ground lower, 12 V, strip minus, the insulated ground wire down column E, and ground upper between (A, 1) and (E, 1).

Every power check is on the bench supply, not the pack: 20 V with the limit at 1 A, the lowest it has, JP1 open, nothing on the other terminals. Minus goes on (A, 1). Plus goes through the 300 Ω chain from "Before the first joint": one end of the chain in the terminal at (A, 3), the supply's plus on the other end.

Each time, measure across the chain first, a probe on each of its ends, on the meter's 20 V range. After a few seconds it reads 0.10 V or less, which is under 0.4 mA. More than that means something draws current that should not: supply off at once, because at a full fault the chain gets hot, and look for D1 or C2 the wrong way round, or a solder bridge. Then measure what the check names. Those voltages are measured against ground.

**Group 1: input and buck**

| Wire | Kind | Run |
|---|---|---|
| Ground, upper | Bare | (A, 1) along row 1 to (V, 1), down to (V, 3). (U, 3) to (W, 3). (D, 1) to (D, 2). (M, 1) to (M, 2) |
| Pack plus, unfused | Bare | (A, 3) to (C, 3) |
| Fused battery, to the buck | Bare | (G, 2) to (G, 3). (G, 3) along row 3 to (L, 3), up to (L, 2). (J, 3) down to (J, 5) |
| Buck output | Bare | (L, 0) along row 0 to (W, 0) |
| Ground, from C2 | Insulated | (J, 6) to (I, 6), up column I to the joint at (I, 1) |

Check without power: no beep from (A, 3) to (A, 1), and none from (W, 0) to (A, 1). Check with power: 3.17 to 3.43 V at (W, 0).

**Group 2: the BEC switch**

| Wire | Kind | Run |
|---|---|---|
| Fused battery, to the switch | Bare | (G, 3) down to (G, 5). (G, 5) along row 5 to (D, 5) |
| Ground, lower | Bare | (A, 7) to (A, 9), on to (C, 9), down to (C, 10), along row 10 to (J, 10). (D, 10) to (D, 12). (I, 10) to (I, 14) |
| BEC input | Bare | (A, 5) to (B, 5), down to (B, 6), on to (D, 6) |
| Q1 gate | Bare | (D, 7) along row 7 to (G, 7), down to (G, 9). (F, 6) to (F, 7) |
| Q2 drain | Bare | (G, 13) to (G, 14) |
| BEC_EN | Bare | (H, 14) to (H, 15), on to (J, 15), down to (J, 16) |
| Ground, upper to lower | Insulated | The joint at (E, 1) straight down column E to the joint at (E, 10) |

Check with power: (A, 5) reads near 0 V; close to the supply voltage would mean Q1 is conducting. Then touch a wire from (W, 0) to (J, 16): (A, 5) jumps to the supply voltage, and falls back when the wire is taken away. That proves Q1 and Q2.

**Group 3: dimmer, divider and the XIAO's pins**

| Wire | Kind | Run |
|---|---|---|
| Fused battery, to the divider | Bare | (H, 3) down to (H, 8), on to (J, 8) |
| ADC | Bare | (N, 2) down to (N, 8). (M, 6) to (N, 6). (N, 2) to (O, 2) |
| 12 V | Bare | (A, 11) to (A, 13) |
| Strip minus | Bare | (A, 15) to (C, 15), up to (C, 13), on to (D, 13) |
| Q3 gate | Bare | (D, 14) to (F, 14). (E, 14) down to (E, 16) |
| 3V3 | Bare | (X, 0) down to (X, 4), along row 4 to (U, 4) |
| BEC_EN | Insulated | (J, 16) to (K, 16), up column K to (K, 3), along row 3 to the XIAO's D1 pin at (O, 3) |
| PWM | Insulated | (I, 16) to (I, 17), along row 17 to (L, 17), up column L to (L, 4), along row 4 to the XIAO's D2 pin at (O, 4) |

### 3. Checks before the XIAO goes on

Without power, with the meter on continuity or ohms:

- **Ground is one net:** (A, 1) beeps to (A, 7), (A, 9), (L, 1), (U, 3), (W, 3), (D, 12), (I, 14) and (J, 6).
- **No short on the battery side:** red probe on (A, 3), then on (G, 3), black on (A, 1). No beep, and the reading climbs while C2 charges.
- **JP1 is open:** no beep between (W, 0) and (X, 0).
- **No short on 3V3:** no beep between (U, 4) and (U, 3).
- **The XIAO's pins to ground:** (O, 2) reads 90 to 100 kΩ, (O, 3) about 10 kΩ, (O, 4) about 100 kΩ.

With power, through the 300 Ω chain as in "2. Wire", and with under 0.10 V across the chain:

| Where | Expect |
|---|---|
| (W, 0), buck output | 3.17 to 3.43 V |
| (O, 2), ADC | About 1.8 V, and never above 2.5 V |
| (O, 3) and (O, 4), BEC_EN and PWM | 0 V |
| (U, 4) and (U, 2), 3V3 and 5V | 0 V |
| (A, 5), BEC input | Near 0 V |

Any of the XIAO's pins reading above 3.3 V has to be found now.

### 4. The XIAO

1. **Flash it while it is still a bare board.** It must hold the firmware, not the board test app, which has no cut-off. From the repository's root, in a shell with ESP-IDF exported (`. ~/esp/esp-idf/export.sh`):

   ```bash
   idf.py -p PORT flash monitor
   ```

   `PORT` is the board's serial port, which `ls /dev/cu.usbmodem*` lists. The command builds the firmware, writes it and shows the log: the board starts and looks for its network. Ctrl+] ends the log. If the flash fails with `No serial data received`, hold BOOT, press and release RESET, release BOOT, and flash again.
2. **Solder it on.** Supply off and USB out. Set the XIAO on its strips with the USB socket towards row 0, and solder its 14 pins from the top.
3. **Leave JP1 open.**

From here on the XIAO stays on the board, and JP1 is the only way to cut it off from the buck.

### Notes on soldering

- Shape each bare run with pliers until it lies flat on its own, tack its two ends, then solder every hole between. Clipped resistor leads do for the short pieces.
- Check each run twice: end to end it beeps, and to the run beside it it does not. Rows 0 and 1 run side by side from column L to V, and so do rows 3 and 4 beside the XIAO.
- At the three joints, (E, 1), (E, 10) and (I, 1), push the tinned end of the insulated wire into the empty hole: it holds itself while it is soldered.
- The MOSFETs' gates are static-sensitive, the 2N7000's most of all. Touch something earthed before handling them.
- The TO-220 tabs are live: Q1's is its drain, at pack voltage while the light is on, and Q3's is strip minus. Keep them clear of the terminal screws and of any metal case.
- The wire from (A, 3) to (C, 3) is not fused: no whiskers, and nothing in the holes beside it.
- Keep the insulated wires out of the antenna area: rows 9 to 11, columns M to W.

## Bring-up

The board is complete and the XIAO is on it. These steps take it from the first boot to the pack. They need the bench supply, the multimeter, Home Assistant and a computer on USB for the log.

Each step names one of three ways to power the board:

| Set-up | USB | JP1 | Supply | What it is for |
|---|---|---|---|---|
| On USB alone | In | Open | Off | Flashing, and a first look at the log |
| With the log | In | Open | On | The XIAO runs from USB and shows its log, while the supply feeds the divider, the BEC and the strip |
| On its own | Out | Closed | On | As in use: the XIAO runs from the buck, and there is no log |

What holds for all of them:

- **USB in means JP1 open.** With JP1 closed, the XIAO's own regulator and the buck would both drive the 3V3 rail. Change JP1 only with the supply off and USB out.
- **With a computer on USB the low-voltage cut-off is off.** The firmware then only logs `below cut-off, ignored: USB host connected`. On the bench supply that costs nothing. On the pack, which has no BMS, nothing stops a lit strip from draining it too far: keep such sessions short and watch the `Pack ... mV` lines.
- **The supply stands in for the pack** until step 7: minus on (A, 1), plus straight on (A, 3), without the 300 Ω chain: the BEC and the strip cannot run through it. Switch it off before anything goes on or off a terminal.
- **Flashing** is the command from "The XIAO" above, `idf.py -p PORT flash monitor`. If it ever fails with `No serial data received`, hold BOOT, press and release RESET, release BOOT, flash again, and press RESET afterwards if the firmware does not start.
- **Settings** are changed in `idf.py menuconfig` and take effect with the next flash.

### 1. First boot, on USB alone

JP1 open, supply off. Plug in USB and watch the log with `idf.py -p PORT monitor`.

| Check | Expect | If not |
|---|---|---|
| The battery line, right at the start | `Pack ... mV (0%) - no pack detected, cut-off disabled`, with a reading near 0 | A reading of some volts: the ADC pin floats. Look at R5 and at the wire from (N, 2) to (O, 2) |
| The network | A XIAO that was on it before logs `On network: ...` by itself. A new one logs `Factory new: searching for a network to join`: open joining in ZHA with Add device | The waits between tries grow to 5 min: press RESET once joining is open |
| The light switched on in Home Assistant, at full brightness | `BEC on` in the log. (J, 16) and (I, 16) read about 3.3 V | A point at 0 V: the XIAO's pin at (O, 3) or (O, 4), or the insulated wire from it |
| The light switched off | `BEC off`, and both points back at 0 V | |

In Home Assistant the board is a light with the manufacturer `DIY` and the model `zb-led-dimmer`.

### 2. The battery reading, with the log

Nothing on J2, J3 and J4 yet. Supply on at 20.0 V, limit 1 A. That is near the cut-off, where the figure counts most.

1. The log gives `Pack ... mV (..%), USB host connected` 5 s after a start and then once a minute, or every 10 s with the light on. Before calibration it can be up to about 0.5 V out.
2. Compare it with the supply's display, not with the meter. The new ratio is 110000 × display ÷ reported, both in millivolts. With 20.00 V on the display and 19730 mV in the log: 110000 × 20000 ÷ 19730 = 111505.
3. Run `idf.py menuconfig` and open "Dimmer: battery". Enter the ratio as "Divider ratio x 10000" (`BATT_DIVIDER_RATIO_X10000`). In the same menu, set "While in cut-off, wake to re-check the pack every N minutes" (`BATT_CUTOFF_RECHECK_MIN`) to 5, for the test in step 6. Flash.
4. The log should now agree with the display at 20.0 V, give or take a few tens of millivolts. At 25.0 V it should still be within about 0.2 V.

The display is the reference because the same device charges and balances the pack, so the firmware and the charger then agree on what a full and an empty pack are. Should the meter be right and the display 1.4 % high, the cut-off would come at a true 19.2 V, 3.2 V a cell, which still leaves a margin.

### 3. The BEC switch, with the log

Supply off. The BEC's input goes on J2 and its output on J3, with C4 across the output, its plus lead on the output's plus. That puts the BEC input plus in (A, 5), the BEC input minus in (A, 7), the BEC output minus in (A, 9) and the BEC output plus in (A, 11). The strip stays off. Supply at 24 V, limit 1 A.

| Check | Expect | If not |
|---|---|---|
| Light off: (A, 5) | Near 0 V | Near the supply voltage: Q1 conducts. Its pin order, or R1 |
| Light on: from Q1's source at (D, 5) to Q1's gate at (D, 7) | About half the supply voltage, 12 V | Clearly lower, or wandering: Q2 is not fully on. (J, 16) must read about 3.3 V; if it does, fit another 2N7000 |
| Light on: (A, 11) against (A, 9) | 12 V, which this meter shows as about 11.8 V | The BEC's own setting and its four wires |
| Light off again: (A, 5) | Drops from the supply voltage to 12 V or less, then sinks slowly, because C4 feeds back through the BEC | Stays at the supply voltage: Q1's pin order, or R1 is missing |
| F1 | Stays whole through every switch-on | Fit the 3 A fuse of the same type. Never a glass fuse: it cannot break the pack's short-circuit current |

### 4. The strip, with the log

Supply off. The strip goes on J4: the strip plus in (A, 13), the strip minus in (A, 15). Supply at 24 V, limit 1.5 A.

| Check | Expect | If not |
|---|---|---|
| On, off and a few changes of brightness | Smooth fades from and to dark | A flicker as it comes on: raise `DIMMER_BEC_SETTLE_MS` from 50 to 100 |
| The lowest brightness Home Assistant can set | A faint, steady light | Dark or flickering: raise `DIMMER_MIN_DUTY` from 16 to between 40 and 80. Then R6 as 68 Ω, then 33 Ω. Then Q3 as an IRLZ34N or IRLZ24N |
| Full brightness: from Q1's source at (D, 5) to Q1's drain at (D, 6) | Under 0.2 V, and Q1 stays cool | Fit the FQP27P06 |
| Full brightness: from Q3's drain at (D, 13) to Q3's source at (D, 12) | Under 0.1 V, and Q3 stays cool | Fit the other IRLZ44N. Not the IRLZ24N, which has the highest on-resistance |
| About 30 % brightness, in a quiet room | No sound | A whine from the BEC or the strip: move C4 right up to the strip's terminal, or add a spare 220 µF there |
| Commands while the light is on | They land as quickly as with the light off | Slow or lost only while lit: R6 as 220 Ω, and keep the strip's leads away from the XIAO's end of the board |

`DIMMER_BEC_SETTLE_MS` and `DIMMER_MIN_DUTY` are in menuconfig under "Dimmer: light output".

### 5. On its own power, and the sleep current

Switch the light off. Then supply off and USB out, and close JP1. Take the BEC's input plus out of its terminal at (A, 5) and keep its bare end clear of the board. Put the meter on its 20 mA range in series with the plus lead: supply plus to the meter, meter to (A, 3). Limit at 1 A, supply on at 24 V.

- **It starts from the buck** and comes back onto the network by itself, usually within seconds. Leave the light off.
- **After half a minute the current settles at roughly 0.1 to 0.3 mA.** It twitches every 3 s, when the XIAO wakes to ask for commands. The figure is an estimate, not yet measured on this design.
- **Clearly more:** supply off, open JP1 and measure again. What is left is the buck, the divider and D1, without the XIAO. If that is the large part, lift one lead of D1 and try the 33 V zener in its place.
- **Do not switch the light on while the meter is in series.** The strip's current is far above the meter's range, and the supply's limit of 1 A is too high to save the meter's fuse. That is why the BEC's input is off its terminal: if the light is switched on anyway, nothing is there to draw that current. With the light off Q1 is open, so the BEC takes no part in this measurement either way.

Then supply off. Take the meter out, put the plus lead back on (A, 3) and the BEC's input plus back in its terminal at (A, 5). Set the limit to 1.5 A, supply on, and switch the light on and off once more from Home Assistant. With the light off a command can take up to 3 s to arrive.

### 6. The cut-off, on its own

This works only without a computer on USB. Watch the strip and Home Assistant. Start at 24 V with the light on, and leave the supply on throughout: switching it off clears the cut-off, as unplugging the pack does.

| Supply | Expect |
|---|---|
| Down to 19.3 V | Within about half a minute the light fades out, Home Assistant shows it off with the battery at 0 %, and the board sleeps. With the light off it takes about 3 min |
| Up to 20.5 V | It stays off, also after the next re-check 5 min later: the cut-off holds until the pack reads 21.0 V |
| Up to 21.5 V | It is back on the network within 5 min, at its next re-check |

Three readings in a row below 19.5 V trigger it, 10 s apart with the light on and 60 s apart with it off.

### 7. The pack

1. Set `BATT_CUTOFF_RECHECK_MIN` back to 60 and flash, on USB alone.
2. Supply off and its leads off J1. USB out. Close JP1.
3. Charge and balance the pack. Below 19.5 V the board goes straight to sleep.
4. Screw the pack's lead into J1 with its XT60 unplugged: the pack minus in (A, 1) and the pack plus in (A, 3). The XT60's housing is marked + and −. With the meter on continuity, its + pin beeps to (A, 3) and its − pin to (A, 1).
5. Plug in the XT60. A small spark is C2 charging. The board joins, and the light works as on the supply.
6. ZHA should show the battery's voltage and percentage. That has not been seen yet, and ZHA may need its Reconfigure button first.

From now on the two rules at the top count for real: no USB while JP1 is closed, and with a computer on USB nothing protects the pack. Take the pack off the board to charge it.

## Changing the layout

Change it in KiCad, then run the two checks.

- A new part or a changed connection goes into the schematic first. Then, in the board editor, Tools, Update PCB from Schematic brings it onto the board.
- On the board, set the grid to 2.54 mm: every hole is on it, with hole (A, 0) at X 101.6 mm, Y 76.2 mm.
- Draw bare wire on B.Cu at 1.0 mm and insulated wire on F.Cu at 0.6 mm. Both widths are in the project's list. A joint of the two is a via, 1.9 mm with a 1.0 mm hole.
- The outline of each footprint on F.Courtyard is the part's body. KiCad uses it to tell when two parts overlap.
