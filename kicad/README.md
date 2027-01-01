# Perfboard layout (KiCad)

The layout of the dimmer on the 5 x 7 cm perfboard, as a KiCad 10 project, so that the build can be tried on screen before anything is soldered. Open `dimmer.kicad_pro` in KiCad. The KiCad files are the source: the layout is changed in KiCad.

It is a draft. KiCad's checks pass, but the board has not been built. "Check before soldering" says what was measured on the real parts and what is still assumed.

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
| Q2 pad 1, R3 | Q2's source lead stands against the side of R3, which is drawn 4.5 mm thick | If R3 is thicker, mount it a little above the board or leaning away from Q2, or move it in KiCad |
| D1 pad 1, U2 | D1's cathode lead comes up at the end of the regulator | Nothing, as long as the regulator sits on its pin header, clear of the board |

## Check before soldering

Measured on the real parts:

- The perfboard has 24 holes by 18, as drawn.
- The regulator's pins run VOUT, GND, VIN from the top with its parts facing up, as drawn: U2 lies over columns H to L with its pin row in column L.
- C2 and C5 are 8 mm cans, and share a footprint. C1 and C3 are the same part, with leads 2.54 mm apart, and share one too.
- There is no socket for the XIAO. It is soldered in on the pin headers that came with it, so it stays on the board: solder it last, after the first power-up check in `docs/ZB-battery-powered.md`. The headers hold it clear of the board, which it needs: the perfboard is double-sided, and the XIAO has bare pads on its underside. The same goes for the regulator.

Still assumed:

- **R3's size.** It is drawn 11 mm long and 4.5 mm thick, and Q2 stands right beside it (the first warning above).

When soldering, mind the pin order of the MOSFETs. Q1 and Q3 (TO-220) are G, D, S seen from the printed front, and stand with their metal tabs towards the terminals. Q2 (2N7000) is S, G, D seen from the flat face, which points to the top of the board.

## Changing the layout

Change it in KiCad, then run the two checks.

- A new part or a changed connection goes into the schematic first. Then, in the board editor, Tools, Update PCB from Schematic brings it onto the board.
- On the board, set the grid to 2.54 mm: every hole is on it, with hole (A, 0) at X 101.6 mm, Y 76.2 mm.
- Draw bare wire on B.Cu at 1.0 mm and insulated wire on F.Cu at 0.6 mm. Both widths are in the project's list. A joint of the two is a via, 1.9 mm with a 1.0 mm hole.
- The outline of each footprint on F.Courtyard is the part's body. KiCad uses it to tell when two parts overlap.
