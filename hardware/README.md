# Door controller board

A single board that replaces the NodeMCU, its USB adapter and the two SSRs: mains in, motor out, with Wi-Fi, the Smilo receiver, current sensing, wall buttons, a photocell and a manual override on one PCB.

**Status: draft schematic and two candidate placements, no routing yet.** This lives on the `pcb` branch and isn't meant for `main` yet. The installed door still runs the NodeMCU + SSR setup from `firmware/`. The firmware hasn't been ported either (see [Firmware changes](#firmware-changes)).

![The two candidate layouts at the same scale](renders/compare.png)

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
| `door-controller.kicad_pcb` | layout A (wide): outline, slots, keep-outs and placed parts, no tracks yet |
| `door-controller-compact.kicad_pcb` | layout B (compact), with its own copies of the project settings (`.kicad_pro`) and rules (`.kicad_dru`) |
| `door-controller.kicad_dru` | custom design rules, e.g. 6.5 mm from mains to low voltage |
| `door_controller.pretty/` | project footprint: the current transformer with pads for its mains loop |
| `door_controller.3dshapes/` | simple stand-in 3D models for parts KiCad's library lacks |
| `door-controller.pdf` | the schematic as a PDF, for viewing without KiCad |
| `bom.csv` | parts list exported from the schematic |
| `renders/` | 3D renders of each layout (top, bottom, two angled views) and `compare.png` |
| `tools/gen_schematic.py` | the netlist the first draft was generated from |
| `tools/place_pcb.py` | the coordinates both placements were generated from |
| `tools/check.sh` | runs ERC and exports the PDF and BOM, using KiCad in Docker |
| `tools/render.sh` | runs DRC and renders the boards in 3D, using KiCad in Docker |

The schematic was generated from `tools/gen_schematic.py`, so every pin has a short wire and a net label rather than drawn connections. It passes ERC with no errors or warnings. The board was placed by `tools/place_pcb.py`.

Both scripts are bootstrap tools. Once someone edits the schematic or the board in KiCad, the KiCad files are the source. After that, don't run `check.sh --gen` or `render.sh --place`, because they overwrite the files. Plain `./hardware/tools/check.sh` and `./hardware/tools/render.sh` only check, export and render.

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

## Placement: two candidates

![Both layouts at the same scale](renders/compare.png)

Both are two-layer boards with the same parts, the same rules, and no tracks yet. Each passes DRC: no clearance, creepage, courtyard or hole errors. What's left in both is the 205 unrouted connections (expected before routing) and some silkscreen overlaps, which get tidied during routing.

| | A: wide | B: compact |
|---|---|---|
| size | 124 × 95 mm (11,780 mm²) | **100 × 80 mm (8,000 mm², −32 %)** |
| mains | strip along the top-left, terminals on the top edge | column down the left edge, terminals on the left edge |
| low-voltage terminals | bottom edge | bottom edge |
| free space | the bottom-right quarter is mostly empty | very little |
| routing | roomy, easy to rework | tighter; mains needs 1.5 mm tracks and both layers in places |
| renders | [top](renders/wide/top.png) · [angled](renders/wide/iso.png) · [back](renders/wide/iso-back.png) · [bottom](renders/wide/bottom.png) | [top](renders/compact/top.png) · [angled](renders/compact/iso.png) · [back](renders/compact/iso-back.png) · [bottom](renders/compact/bottom.png) |

**What both share:**
- **Four parts cross the mains/low-voltage line:** PS1, T1, K1 and K2. Each has its mains pins on one side and low-voltage pins on the other, with a milled slot under it to lengthen the creepage path.
- **The isolation band between the zones is a keep-out:** no tracks, vias or copper pours.
- **DRC enforces 6.5 mm clearance and creepage from any mains net to anything else** (`door-controller.kicad_dru`).
- **The ESP32 is top-right,** with its antenna at the board edge over a copper keep-out. USB-C is on the right edge, and RESET and BOOT/LEARN are next to the module.
- **The power circuitry sits next to PS1's 12 V pins:** bulk capacitor, voltage sensing, polyfuse and the 3.3 V buck.
- **The four input channels sit above their terminals** (WALL J4, PHOTOCELL J5, AUX J6), whose wire entries face the bottom edge.
- **Four mounting holes for printed pegs or nylon screws.** Holes in the mains zone need plastic.
- **The 433 MHz receiver module stands up from its socket** and isn't in the renders.

### A: wide

![Layout A](renders/wide/iso.png)

- **Mains is the top-left strip,** y < 40 mm and x < 90 mm, with the mains terminals on the top edge.
- **PS1 and both relays stand vertically across the boundary,** mains pins up.
- **The receiver is bottom-right,** far from everything noisy.
- **Width and height are fixed by the parts.** The width comes from the mains strip plus the ESP32, the height from the left column (fuse, PS1, power).
- **There's spare room in the bottom-right quarter.**

### B: compact

![Layout B](renders/compact/iso.png)

- **Mains is a 34 mm column down the left edge.** The terminals sit on that edge with their wire entries facing out: J1 at the top, then J3, then J2. The fuse, the upright fusible resistor and the varistor fill the rest.
- **PS1, T1, K1 and K2 stack in one column across a vertical boundary** at x = 34–39.5 mm. The two relays are 17 mm apart, which leaves a lane between them for the K1 NC to K2 COM link.
- **The low-voltage side is one solid rectangle:**
  - the current-transformer circuit next to T1;
  - the relay drivers beside the coils;
  - the power circuitry under PS1;
  - the ESP32, buttons and USB top-right;
  - the receiver socket on the right edge;
  - the photocell switch and the inputs above the bottom terminals.
- **Routing check:** every mains connection has a path with ≥ 2.5 mm clearance at 1.5 mm track width, using the bottom layer where two cross. That still needs confirming during routing.
- **The receiver is about 6 mm from the buck converter's inductor,** closer than in A. Its 3.3 V supply is filtered (FB1, C14, C15); watch reception on the first board.

**3D models:**
- KiCad's library has no model for the IRM-05, the ZMCT103C or the HRO USB-C socket. They're simple boxes of the right size in `door_controller.3dshapes/`; the ZMCT103C one also shows its mains wire loop.
- The relays use KiCad's RT2 model, which has the same body.

**Next:**
- **Pick a layout.** Delete the other board (and, for B, rename it to `door-controller.kicad_pcb`).
- **Route:**
  - mains tracks 1.5–2 mm wide;
  - a ground pour on the low-voltage side only;
  - short loops for the buck converter;
  - the CT signal routed away from the relay drivers.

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

## Layout rules (for the PCB stage)

- **Mains nets are named `AC_*`.** The project's `Mains` net class (3 mm clearance, 2 mm tracks) applies to them through the pattern `*AC_*`.
- **Keep the low-voltage side at least 6 mm from mains,** with a milled slot under PS1, T1 and the relays where they cross the gap. No copper pour and no vias in the gap.
- **Keep at least 3 mm between `AC_*` nets.** L, UP and DOWN see 400–500 V between each other.
- **Join PE off the board.** PE doesn't go through the PCB: join mains PE and motor PE with a lever connector in the box. A PCB trace can't carry the fault current until the breaker trips.
- **Cover the fuse holder.** F1's holder is the open Schurter 0031.8201, so give it its cover, or switch to a closed holder.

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

## Open items before layout

- **ZMCT103C hole and height.** The project footprint assumes the hole runs through the body's short side, at its centre; both loop pads sit 10.5 mm out on the mains side. Listings give the height as 13–18 mm, and the stand-in model uses 15.5 mm. Check both against a real part.
- **Receiver pin order and height.** The socket is VCC, DATA, DATA, GND (RX470-4 / generic 433 MHz order); check it against the WL101-341's silkscreen. The module stands up from the socket, so its height sets the box's inside height at that corner.
- **Terminal pin spacing.** Neighbouring pads on the 5.08 mm mains terminals are 2.48 mm apart, which a DRC rule allows for J1–J3 only. J2 already leaves its middle position empty. If more creepage is wanted on J3 (L, RET, UP, DOWN), add milled slots between its pads or use 7.5 mm terminals.
- **Fuse rating.** Size F1 at about 1.5–2× the motor's rated current, slow-blow (T3.15A suits a motor up to ~1.5–2 A).
- **AP63203 parts.** Check the inductor and capacitor values against the AP63203 datasheet's table for 3.3 V.
- **IRM-05-12 capacitive load.** Check its maximum output capacitance against C3 (470 µF).
- **Part numbers.** Pick exact parts (and LCSC numbers, if JLCPCB assembles it) for the passives, LEDs, buttons, PTC and fusible resistor.
- **Override buttons.** Pick a 22 mm button with a 1 NO + 1 NC block and a proper mains rating.
