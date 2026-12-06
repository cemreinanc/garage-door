# Door controller board

A single board that replaces the NodeMCU, its USB adapter and the two SSRs: mains in, motor out, with Wi-Fi, the Smilo receiver, current sensing, wall buttons, a photocell and a manual override on one PCB.

**Status: draft schematic and a routed 100 × 80 mm board that passes DRC, with every part an in-stock LCSC part and JLCPCB order files ready ([Ordering](#ordering-from-jlcpcb)); not yet checked against real parts or ordered.** This lives on the `pcb` branch and isn't meant for `main` yet. The installed door still runs the NodeMCU + SSR setup from `firmware/`. The firmware hasn't been ported either (see [Firmware changes](#firmware-changes)).

![The routed board](renders/iso.png)

```
230 V in ─ F1 ─ RV1 ─┬─ R1 ─ PS1 (IRM-05-12, isolated) ─ +12 V ─┬─ relay coils, photocell power, inputs
                     │                                         └─ buck ─ +3.3 V ─ ESP32-C3, receiver
                     └─ T1 (current) ─ override buttons ─ K1 / K2 (interlocked) ─ motor
```

## Files

| file | what it is |
|---|---|
| `door-controller.kicad_pro` | KiCad 10 project; open this one |
| `door-controller.kicad_sch` | root sheet: overview and the four sheets below |
| `mains.kicad_sch` | mains input, fuse, surge, supply, current transformer, relays, override |
| `power.kicad_sch` | 12 V rail, 3.3 V buck, voltage sensing |
| `mcu.kicad_sch` | ESP32-C3 module, buttons, LED, USB-C, 433 MHz receiver socket |
| `inputs.kicad_sch` | wall-button, photocell and AUX inputs, photocell transmitter switch |
| `door-controller.kicad_pcb` | the board: 100 × 80 mm, two layers, placed and routed |
| `door-controller.kicad_dru` | custom design rules, e.g. 6.5 mm from mains to low voltage |
| `door_controller.pretty/` | project footprints: the current transformer with pads for its mains loop, the BLX-A-B fuse holder, R1 with a courtyard that fits its real shape |
| `door_controller.3dshapes/` | simple stand-in 3D models for parts KiCad's library lacks |
| `door-controller.pdf` | the schematic as a PDF, for viewing without KiCad |
| `bom.csv` | parts list exported from the schematic |
| `renders/` | 3D renders (top, bottom, two angled views) and plots of each copper layer |
| `jlcpcb/` | JLCPCB order files (Gerbers zip, BOM, CPL) and `estimate.md`, the cost estimate |
| `tools/gen_schematic.py` | the netlist the first draft was generated from |
| `tools/place_pcb.py` | part positions, outline, slots, keep-outs and silkscreen labels |
| `tools/route_pcb.py` | the hand-drawn mains and buck tracks, the autorouter hand-off, ground pours and stitching |
| `tools/route.sh` | places and routes the board from the schematic (KiCad and Freerouting in Docker) |
| `tools/check.sh` | runs ERC and exports the PDF and BOM, using KiCad in Docker |
| `tools/render.sh` | runs DRC and renders the board in 3D, using KiCad in Docker |
| `tools/jlc_export.sh` | writes the JLCPCB order files to `jlcpcb/` (KiCad in Docker; runs `jlc_files.py`) |
| `tools/jlc_quote.py` | looks every part up in JLCPCB's library (live price, stock) and writes `jlcpcb/estimate.md` |

The schematic was generated from `tools/gen_schematic.py`, so every pin has a short wire and a net label rather than drawn connections. It passes ERC with no errors or warnings. The board comes from `tools/route.sh`, which runs `place_pcb.py`, `route_pcb.py` and the Freerouting autorouter.

These are bootstrap tools. Once someone edits the schematic or the board in KiCad, the KiCad files are the source. After that, don't run `check.sh --gen` or `route.sh`, because they overwrite the files. Plain `./hardware/tools/check.sh` and `./hardware/tools/render.sh` only check, export and render.

## Decisions

### ESP32-C3 instead of ESP-12F

Both cost about the same. On LCSC, an [ESP32-C3-WROOM-02-N4](https://www.lcsc.com/product-detail/C2934560.html) is about $3.1 for one, and an [ESP-12F](https://www.lcsc.com/product-detail/C82891.html) is about $2.3–2.8. The ESP-12F board would also need a USB-serial chip to get USB flashing, which the C3 has built in. So the module costs ~$0.5 more and the board total comes out even. The C3 wins on what this board needs:

- **More pins.** This board uses 15 GPIOs. The ESP-12F has about 6 that are free and safe to use.
- **A usable ADC while Wi-Fi is on.** Current sensing samples at a few kHz on ADC1. On the ESP8266, fast `analogRead` disturbs Wi-Fi.
- **Native USB.** The first flash and the serial log go over USB-C with no extra chip.
- **Dual OTA partitions with rollback,** plus newer Arduino and ESP-IDF support.

The cost is a firmware port (see [Firmware changes](#firmware-changes)). The door logic, decoder and position log are plain C++ and carry over as they are.

The WROOM-02 module was picked over the smaller MINI-1 because it has castellated pads like the ESP-12F, so it can be hand-soldered and reworked.

### Mechanical relays instead of SSRs

The motor capacitor puts roughly 1.5–2× mains across whichever switch is off. That is why the SSR-40 DA sits near its 380 V limit. An open relay contact handles it easily. The two SPDT relays are wired as an interlock:

```
L ── K1 COM ── K1 NO ── motor UP
     K1 NC ─── K2 COM ── K2 NO ── motor DOWN
```

K2 only gets L through K1's NC contact, so UP and DOWN can never both be live. That holds even with a firmware bug, a failed driver transistor or a welded contact. If both relays are on, UP wins.

The relays are TE RT314012 (RT1 series, 16 A, 12 V coil, reinforced insulation between coil and contacts). The Hongfa HF115F/012-1ZS3 is a common alternative.

**They stay off while the ESP32 boots.** A relay needs several milliseconds of coil current to pull in, so the C3's power-up glitches (5 ns to 50 µs) can't close one. A pin held high would, though. The relays are on GPIO4 and GPIO5, which have no internal pull-up at reset, and each driver gate has a 10 k pull-down. GPIO6 does have a pull-up at reset ([ESP32-C3 datasheet](https://documentation.espressif.com/esp32-c3_datasheet_en.pdf), table 2-1, note 6), so it's used for an input instead.

**On USB power alone they can't pull in.** The coils run from 12 V, and USB only feeds the 3.3 V buck. Flashing over USB can never move the door.

### Current sensing (included)

A ZMCT103C current transformer sits on the motor's feed, after the supply's tap, so it only sees motor current. Its primary is one turn of double-insulated wire: from a mains pad, through the transformer's hole, back over its top, to a second mains pad. Both pads sit on the mains side, and the wire's insulation keeps the low-voltage secondary isolated. The ESP32 samples the burden voltage on ADC1 and computes the RMS. This lets the firmware:

- **Stop at the exact end.** The motor's limit switch cuts the current, so the relay can turn off right away instead of running on for 50 % + 10 s.
- **Measure the travel times itself.** Every full run sets them, so setup step 3 goes away.
- **Report faults.** It can see a door already at its end, a tripped thermal cut-out, a blown fuse or a disconnected motor.
- **Notice an override run.** Current flowing while no relay is on means someone used the override buttons, so the position becomes unknown.

### Wall buttons, photocell, AUX (included)

There are four inputs, all the same circuit: 12 V through 2k2 and an optocoupler's LED to the terminal. A contact, or an open-collector output, from the terminal to GND turns the input on with 5 mA, which is enough to keep contacts clean. A TVS diode takes surges from long cables, and a reverse diode protects the LED from wrong wiring.

| terminal | use |
|---|---|
| J4 WALL: OPEN, CLOSE, GND | wall buttons. With only one button, wire it to either input; cycle mode works from both. |
| J5 PHOTOCELL: +12V, TX+, GND, NC contact | a standard garage safety photocell (most run on 12–24 V AC/DC) |
| J6 AUX: IN, GND, +12V | spare: a second photocell, a door-closed reed switch, etc. |

**The photocell input is fail-safe.** Wire the receiver's NC contact. An open input means the beam is broken, the cable is cut or the photocell has no power, and all three count as blocked.

**The transmitter's power is switched,** on J5's TX+ (Q3/Q4). Before closing, the firmware turns the transmitter off and expects the input to open. That proves the receiver's contact isn't stuck closed, the same self-test commercial garage controllers do.

`+12V_EXT` for the terminals is fused by a 200 mA PTC.

### Manual override (included)

Two mains-rated pushbuttons wire into J3 and drive the motor directly, so the door still works if the low-voltage side is dead (ESP32, supply, relay drivers, firmware). Each button needs **1 NO + 1 NC** contact, e.g. standard 22 mm panel buttons (LA38-11 type):

```
J3-1 OVR L ─── UP COM
               UP NO ──── J3-3 OVR UP  (motor UP)
               UP NC ──── DOWN COM
                          DOWN NO ── J3-4 OVR DN  (motor DOWN)
                          DOWN NC ── J3-2 OVR RET (back to the relays)
```

- **The override takes over.** Pressing either button disconnects L from the relays, so a relay can never fight the override.
- **UP and DOWN can't both be live.** The same chain trick as the relays applies: pressing both gives UP.
- **No buttons fitted:** put a wire link between J3-1 and J3-2.
- **It's protected the same way.** The override runs after the fuse and through the current transformer, so it's fused and the firmware sees it.
- **Mount the buttons in the box lid, with plastic actuators.** They switch mains, so they need the same care as the rest of the mains wiring.

An off-the-shelf wall shutter switch is *not* a drop-in replacement. Its buttons have no NC contact, so it can't cut the relays off.

### Box

The box will be 3D printed and designed later, once the board outline exists. The board needs:

- **A plastic box.** Metal would block 433 MHz and Wi-Fi.
- **The ESP32's antenna at the board edge,** with no copper under it.
- **The receiver at the end farthest from the relays and the supply,** with its 17.3 cm antenna wire leading out of the box.
- **Mains terminals on one edge and low-voltage terminals on another,** with cable entries to match.

### Mains terminals

| terminal | pins |
|---|---|
| J1 MAINS IN | 1 L, 2 N, 3 N for the motor (its blue wire) |
| J2 MOTOR | 1 UP (brown), 2 empty, 3 DOWN (black) |
| J3 OVERRIDE | 1 L, 2 RET, 3 UP, 4 DOWN (see above) |

- **Both neutrals land on J1,** so N stays in one place on the board instead of running across it to the motor terminal.
- **J2's middle position is empty.** The two motor wires can be up to ~2× mains apart, and the gap puts 10 mm between them.
- **PE goes to a lever connector in the box,** not through the board.

## Board

| | |
|---|---|
| size | 100 × 80 mm, two layers, 1.6 mm |
| tracks | mains 1.5 mm (1.2 mm in the lane between the relays), 12 V and coils 0.5 mm, supplies 0.4–0.6 mm, signals 0.25 mm (0.15 mm minimum at fine-pitch pads) |
| vias | 0.6 / 0.3 mm, 0.7 / 0.35 mm on supply nets; 0.2 mm holes only inside the ESP32 footprint |
| DRC | 0 errors, 0 unconnected pads; 10 silkscreen warnings, all part outlines (relays, T1, USB-C, ESP32) crossing a slot or the board edge, which the board maker clips |

| top copper | bottom copper (seen from below) |
|---|---|
| ![top copper](renders/copper-top.png) | ![bottom copper](renders/copper-bottom.png) |

3D: [top](renders/top.png) · [angled](renders/iso.png) · [back](renders/iso-back.png) · [bottom](renders/bottom.png)

### Placement

- **Mains is a 34 mm column down the left edge.** The terminals sit on that edge with their wire entries facing out: J1 at the top, then J3, then J2. The fuse holder, the upright fusible resistor R1 and the varistor fill the rest. R1 stands with its body at the right end, clear of the fuse holder.
- **PS1, T1, K1 and K2 cross the mains/low-voltage line in one column.** Each has its mains pins on the left and low-voltage pins on the right, with a milled slot under it to lengthen the creepage path. The band between the zones (x = 34–39.5 mm) is a keep-out: no tracks, vias or pours.
- **The low-voltage side is one rectangle:**
  - the current-transformer circuit next to T1, and the relay drivers beside the coils;
  - the 12 V rail and the 3.3 V buck under PS1's DC pins;
  - the ESP32 top-right, with its antenna at the board edge over a copper keep-out; RESET, BOOT/LEARN and USB-C below it;
  - the photocell transmitter switch right of the buck;
  - the 433 MHz receiver socket on the right edge, about 18 mm from the buck's inductor (it was 6 mm in the first placement);
  - the four input channels above their terminals on the bottom edge.
- **Every terminal has its pin names on the silkscreen** (L N N; L RET UP DN; UP – DN; OPEN CLS GND; +12V TX+ GND BEAM; IN GND +12V). Reference labels that had no free spot are hidden (C7, C8, C10, C14, D2, D4, FB1, L1, Q3, R31, R32, U2, U7); they're still on the fabrication layer.
- **Mounting holes H1 and H2 are in the mains zone: use nylon screws or printed pegs there.**

### Routing

- **Mains is drawn by hand** (`MAINS` in `route_pcb.py`). Every mains net keeps 2.5 mm from the others and 6.5 mm from low voltage. Two nets cross another on the bottom layer: AC_L_CT (back from the CT loop to J3-1) and the DOWN link to J3-4. The K1 NC → K2 COM link and UP's link to J2-1 share the 6.5 mm lane between the relays' contact rows, at 1.2 mm.
- **The 3.3 V buck is drawn by hand too** (`BUCK`):
  - C7 and C6 sit right under U2's VIN and GND pins, which keeps the input loop to a few millimetres;
  - SW goes straight to L1 next to U2, with the boost cap C8 beside its pins;
  - C10 and C9 sit under L1, with a ground track back to U2 and two vias to the bottom pour;
  - the feedback divider R31/R32 sits right above U2's FB pin; R31's top end senses the output caps through the bottom layer.
- **Freerouting does the rest.** While it routes, a temporary keep-out covers the mains side plus 6.5 mm, so no low-voltage track can come close; DRC checks the result against the real rules.
- **Ground is a pour on both layers** of the low-voltage side, plus stitching vias: one on a 4 mm grid wherever both layers have room, and one in every pocket of copper that tracks cut off.
- **The run is reproducible.** `route.sh` sorts the autorouter's input and runs it on one thread, so the same schematic gives the same tracks.

**3D models:**
- KiCad's library has no model for the IRM-05, the ZMCT103C or the HRO USB-C socket. They're simple boxes of the right size in `door_controller.3dshapes/`; the ZMCT103C one also shows its mains wire loop.
- The relays use KiCad's RT2 model, which has the same body.
- The 433 MHz receiver module stands up from its socket and isn't in the renders.

**Before ordering:**
- **Look over the autorouted tracks in KiCad.** They pass DRC, but an autorouter makes detours a person wouldn't, and a few tracks run long.
- **Settle the open items below,** especially the ZMCT103C's real dimensions.

## Ordering from JLCPCB

Every part is an LCSC part number (the `LCSC` field in the schematic), checked in stock on 2026-12-06, so JLCPCB can assemble the whole board: the surface-mount parts by machine, the through-hole parts by hand.

**Estimate** (`jlcpcb/estimate.md`, from `tools/jlc_quote.py`; JLCPCB's live part prices and its Economic PCBA fees; before shipping and import tax):

| | 2 boards | 5 boards | 10 boards |
|---|---|---|---|
| bare boards | $2.00 | $2.00 | $5.00 |
| surface-mount parts | $19.47 | $33.24 | $56.71 |
| through-hole parts | $31.24 | $71.98 | $140.88 |
| assembly fees | $37.81 | $42.36 | $49.93 |
| **total** | **$90.53** | **$149.57** | **$252.52** |
| **per board** | **$45.26** | **$29.91** | **$25.25** |

- **The fees:** $9.71 setup and stencil; $3.07 for each of the 7 extended surface-mount part types (ESP32 module, AP63301, LTV-357T, SMAJ15A, PTC, inductor, USB-C); $0.0016 per SMD joint; $3.58 plus $0.0164 per joint for hand-soldering the through-hole parts. Through-hole parts carry no per-type fee.
- **Through-hole parts are the biggest cost:** the Mean Well supply ($4.75), the two TE relays ($2.27 each) and the Phoenix terminals (about $3.50 a board) make up most of it.
- **JLCPCB doesn't fit:** the fuse (Littelfuse 02183.15MXP, LCSC C142708, $0.15) in F1's holder, and T1's primary loop (a short double-insulated mains wire through the CT, soldered to its two mains pads).
- **Low stock to watch:** the relays (204 at LCSC) and the PT 1,5/3 terminals (122). Recheck with `jlc_quote.py` before ordering.

**Parts changed to get everything from LCSC:**

| part | was | now | why |
|---|---|---|---|
| U2 | AP63203WU (fixed 3.3 V) | AP63301WU-7 + R31 47k / R32 15k | AP63203 out of stock; same family and pins, adjustable (3.31 V) |
| L1 | 4.7 µH | 6.8 µH FNR4030S6R8MT | the AP63301 switches at 500 kHz instead of 1.1 MHz |
| F1 | Schurter 0031.8201 holder | XFCN BLX-A-B holder | Schurter out of stock; new footprint (22.3 mm pitch) |
| J5 | Phoenix PT 1,5/4-3,5-H | Xinlaiya XY350V-3.5-4P | Phoenix out of stock; same pitch, fits the footprint |
| SW1, SW2 | E-Switch TL3342 | XKB TS-1187A (basic part) | E-Switch out of stock; KiCad footprint for the XKB part |
| D7 | green 0603 | green 0805 KT-0805G (basic part) | no green 0603 in JLCPCB's basic parts |
| U7 | USBLC6-2SC6 | SRV05-4 (preferred part) | same pins, no per-type fee |
| RV1 | TDK S14K300 | RUILON 14D471K | same rating, in stock |

**To order:**
1. `./hardware/tools/jlc_export.sh` (re)writes `jlcpcb/door-controller-gerbers.zip`, `bom.csv` and `cpl.csv`.
2. On jlcpcb.com, upload the Gerbers zip; 2 layers, 1.6 mm, 5 boards. Turn on PCB Assembly: Economic, top side, 2 or 5 boards.
3. Upload `bom.csv` and `cpl.csv`. In the placement preview, check each part's rotation, especially the SOT-23s, the optocouplers, the diodes, the USB-C socket and the ESP32 module. KiCad and JLCPCB don't always agree on a footprint's zero rotation, and the preview is where to fix it.
4. `python3 hardware/tools/jlc_quote.py` updates the estimate with current prices.

**PCBWay** doesn't publish its assembly prices; it quotes from the same files. For an order this small, expect it to come to roughly 1.5–2× JLCPCB.

## GPIO map

| GPIO | net | notes |
|---|---|---|
| IO0 | CT_ADC | ADC1, motor current |
| IO1 | VSENSE | ADC1, 12 V rail (12 V → 2.16 V) |
| IO2 | PHOTO_TX_EN | strapping pin, 10 k pull-up: transmitter on at boot |
| IO3 | RF_DATA | 433 MHz receiver |
| IO4 | RELAY_UP | no pull-up at reset, 10 k pull-down |
| IO5 | RELAY_DOWN | no pull-up at reset, 10 k pull-down |
| IO6 | IN_OPEN | LOW = pressed |
| IO7 | IN_CLOSE | LOW = pressed |
| IO8 | LED_STATUS | strapping pin, LED to 3.3 V, LOW = on |
| IO9 | BOOT | strapping pin, BOOT / LEARN button |
| IO10 | IN_PHOTO | LOW = beam clear |
| IO18 / IO19 | USB D− / D+ | native USB |
| IO20 | IN_AUX | LOW = active |
| IO21 | TXD | ROM boot log, test point only |

## Power budget (12 V, peak)

| load | current |
|---|---|
| ESP32-C3 at a Wi-Fi transmit peak (~350 mA at 3.3 V, through the buck) | ~115 mA |
| relay coil, one on (both for a moment during a firmware fault) | 33 mA (66 mA) |
| relay LEDs | 2 mA each |
| photocells (budget) | 100 mA |
| inputs, all four closed | 20 mA |
| **total** | **~305 mA** of the IRM-05-12's 420 mA |

**Power-fail save.** VSENSE lets the firmware notice the 12 V rail falling when mains goes off. C3 (470 µF) then keeps the ESP32 running for an estimated few tens of milliseconds. That's enough to turn the relay off and append the exact position to the log, so a power cut mid-move no longer makes the position unknown. Measure the real hold-up time on the first board.

## Layout rules

- **Mains nets are named `AC_*`.** The project's `Mains` net class (2.5 mm clearance) applies to them through the pattern `*AC_*`.
- **6.5 mm clearance and creepage from mains to low voltage,** checked by DRC (`door-controller.kicad_dru`), with a milled slot under PS1, T1 and the relays where they cross the gap. No copper pour and no vias in the gap.
- **2.5 mm between `AC_*` nets.** L, UP and DOWN see 400–500 V between each other, and 2.5 mm covers that as functional insulation. The 5.08 mm terminals' own pads are 2.48 mm apart, allowed by a rule for J1–J3 only.
- **Join PE off the board.** PE doesn't go through the PCB: join mains PE and motor PE with a lever connector in the box. A PCB trace can't carry the fault current until the breaker trips.
- **Cover the fuse holder.** F1's holder (BLX-A-B) is open: the box has to keep fingers off it, or it needs a cover.

## Firmware changes

The board needs a port of `firmware/smilo_bridge` to the ESP32-C3. It could stay Arduino, on the arduino-esp32 core:

- **Libraries:** `ESP8266WiFi` → `WiFi`, `ESP8266WebServer` → `WebServer`, `ESP8266HTTPUpdateServer` → `HTTPUpdateServer`, `ESP8266mDNS` → `ESPmDNS`. `PubSubClient` works as it is.
- **Storage:**
  - Settings can stay on `EEPROM`, which arduino-esp32 stores in NVS.
  - The position log needs its own flash partition, with `esp_partition_read` / `write` / `erase_range` behind the existing `PosFlash` function pointers ([smilo_bridge.ino:246](../firmware/smilo_bridge/smilo_bridge.ino)).
  - `ESP.getChipId()` comes from the MAC address instead.
- **`flash.sh`:** a new FQBN (`esp32:esp32:esp32c3` with USB CDC on boot), a partition table, and the OTA script pointed at the new `/update`.
- **Pins:** take them from the GPIO map above.

New features on top:

- **Current sensing:** end detection, automatic travel times, fault reporting, override detection. This mostly changes `door_ctl.h`, and its host test can simulate the current.
- **Wall inputs:** OPEN and CLOSE go into the same press logic as the remotes.
- **Photocell:**
  - No closing while the beam is blocked.
  - While closing, a blocked beam stops the door and opens it again.
  - The transmitter self-test runs before each close.
- **Power-fail save** from VSENSE.

## Open items

- **ZMCT103C hole and height.** The project footprint assumes the hole runs through the body's short side, at its centre; both loop pads sit 10.5 mm out on the mains side. Listings give the height as 13–18 mm, and the stand-in model uses 15.5 mm. Check both against a real part.
- **Receiver orientation and height.** The socket is VCC, DATA, DATA, GND from pin 1 (the square pad, at the top). The module in hand has the same four pins as GND, DATA, DATA, VCC, so plug it in with its VCC pin at pin 1. It stands up from the socket, so its height sets the box's inside height at that corner.
- **Terminal pin spacing.** Neighbouring pads on the 5.08 mm mains terminals are 2.48 mm apart, which a DRC rule allows for J1–J3 only. J2 already leaves its middle position empty. If more creepage is wanted on J3 (L, RET, UP, DOWN), add milled slots between its pads or use 7.5 mm terminals.
- **Fuse rating.** Size F1 at about 1.5–2× the motor's rated current, slow-blow (T3.15A suits a motor up to ~1.5–2 A).
- **AP63301 parts.** Check the inductor (6.8 µH), the output caps (2 × 22 µF) and the divider (47k / 15k) against the AP63301 datasheet's table for 3.3 V. If any part's footprint changes, the hand-drawn buck tracks in `route_pcb.py` need to follow.
- **Substitute footprints.** The BLX-A-B fuse holder's footprint comes from LCSC's EasyEDA data, and J5's XY350V terminal is assumed to have its wire entry on the same side as the Phoenix part. Check both against the datasheets or a real part.
- **IRM-05-12 capacitive load.** Check its maximum output capacitance against C3 (470 µF).
- **Override buttons.** Pick a 22 mm button with a 1 NO + 1 NC block and a proper mains rating.
