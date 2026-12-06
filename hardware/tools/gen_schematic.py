#!/usr/bin/env python3
"""First draft of the door controller schematic, generated from a netlist.

The PARTS below are the whole circuit: every part, its value, footprint and
the net on each pin. This script turns them into a KiCad 10 project in
hardware/: a root sheet plus four sub-sheets. Every pin gets a short wire
and a net label, so the drawing is exactly the netlist written here.

This is a bootstrap tool. Once someone edits the schematic in KiCad, the
.kicad_sch files are the source and this script is out of date; don't run
it again over hand edits.

    python3 hardware/tools/gen_schematic.py [--symbols DIR]

DIR is KiCad's symbol library folder. hardware/tools/check.sh runs this in
the kicad/kicad Docker image, then upgrades the files and runs ERC.
"""
import argparse
import copy
import math
import os
import re
import uuid

PROJECT = "door-controller"
DATE = "2026-12-06"
REV = "A (draft)"
NS = uuid.UUID("6f1c2d0e-2b55-4c1e-9a43-5d3f0e7a9b10")  # stable UUIDs between runs

# --------------------------------------------------------------- s-expressions


class A(str):
    """An unquoted atom (keyword) in the output."""


TOK = re.compile(r'\s*(?:(\()|(\))|("(?:[^"\\]|\\.)*")|([^\s()"]+))')


def parse(text):
    stack = [[]]
    pos = 0
    while True:
        m = TOK.match(text, pos)
        if not m or m.end() == pos:
            break
        pos = m.end()
        o, c, s, a = m.groups()
        if o:
            stack.append([])
        elif c:
            x = stack.pop()
            stack[-1].append(x)
        elif s is not None:
            stack[-1].append(s[1:-1].replace('\\"', '"').replace("\\\\", "\\"))
        elif a is not None:
            stack[-1].append(A(a))
    return stack[0]


def num(v):
    s = "%.4f" % v
    s = s.rstrip("0").rstrip(".")
    return "0" if s in ("-0", "") else s


def dump(x, ind=0):
    if isinstance(x, list):
        if not x:
            return "()"
        if all(not isinstance(e, list) for e in x):
            return "(" + " ".join(dump(e) for e in x) + ")"
        out = "(" + dump(x[0])
        for e in x[1:]:
            out += "\n" + "\t" * (ind + 1) + dump(e, ind + 1)
        return out + "\n" + "\t" * ind + ")"
    if isinstance(x, A):
        return str(x)
    if isinstance(x, bool):
        return "yes" if x else "no"
    if isinstance(x, (int, float)):
        return num(float(x))
    return '"' + str(x).replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n") + '"'


def find(x, key):
    return [e for e in x if isinstance(e, list) and e and e[0] == key]


def get(x, key):
    r = find(x, key)
    return r[0] if r else None


def uid(*key):
    return str(uuid.uuid5(NS, "/".join(str(k) for k in key)))


def font(size=1.27, bold=False):
    f = [A("font"), [A("size"), size, size]]
    if bold:
        f.append([A("bold"), A("yes")])
    return f


# ------------------------------------------------------------------ libraries


class Libs:
    def __init__(self, folder):
        self.folder = folder
        self.raw = {}

    def node(self, lib, name):
        if lib not in self.raw:
            with open(os.path.join(self.folder, lib + ".kicad_sym")) as f:
                top = parse(f.read())[0]
            self.raw[lib] = {e[1]: e for e in find(top, "symbol")}
        return self.raw[lib][name]

    def flat(self, lib_id):
        """The symbol with any 'extends' resolved, named like a schematic's lib_symbols."""
        lib, name = lib_id.split(":")
        s = copy.deepcopy(self._flat(lib, name))
        s[1] = lib_id
        return s

    def _flat(self, lib, name):
        node = self.node(lib, name)
        ext = get(node, "extends")
        if not ext:
            return node
        base = copy.deepcopy(self._flat(lib, ext[1]))
        derived = {p[1]: p for p in find(node, "property")}
        out = [A("symbol"), name]
        for e in base[2:]:
            if isinstance(e, list) and e[0] == "property":
                out.append(derived.pop(e[1], e))
            elif isinstance(e, list) and e[0] == "symbol":
                e = list(e)
                e[1] = name + e[1][len(base[1]):]
                out.append(e)
            else:
                out.append(e)
        for p in derived.values():
            out.insert(2, p)
        return out

    def pins(self, lib_id):
        s = self.flat(lib_id)
        out = []
        for sub in find(s, "symbol"):
            if sub[1].rsplit("_", 1)[-1] not in ("0", "1"):
                continue  # alternate body style
            for p in find(sub, "pin"):
                at = get(p, "at")
                out.append({
                    "num": get(p, "number")[1],
                    "name": get(p, "name")[1],
                    "type": str(p[1]),
                    "x": float(at[1]),
                    "y": -float(at[2]),  # schematic y points down
                    "ang": float(at[3]) if len(at) > 3 else 0.0,
                })
        return out

    def body(self, lib_id):
        """Bounding box of the drawing (not the pins), schematic coordinates."""
        s = self.flat(lib_id)
        xs, ys = [], []

        def add(x, y):
            xs.append(float(x))
            ys.append(-float(y))

        for sub in find(s, "symbol"):
            for g in sub[2:]:
                if not isinstance(g, list):
                    continue
                if g[0] == "rectangle":
                    add(*get(g, "start")[1:3])
                    add(*get(g, "end")[1:3])
                elif g[0] in ("polyline", "bezier"):
                    for xy in find(get(g, "pts"), "xy"):
                        add(*xy[1:3])
                elif g[0] == "circle":
                    c = get(g, "center")
                    r = float(get(g, "radius")[1])
                    add(float(c[1]) - r, float(c[2]) - r)
                    add(float(c[1]) + r, float(c[2]) + r)
                elif g[0] == "arc":
                    for k in ("start", "mid", "end"):
                        add(*get(g, k)[1:3])
        for p in self.pins(lib_id):
            xs.append(p["x"])
            ys.append(p["y"])
        if not xs:
            return (-1.27, -1.27, 1.27, 1.27)
        return (min(xs), min(ys), max(xs), max(ys))


# ---------------------------------------------------------------------- parts

POWER = {"GND": "power:GND", "+3V3": "power:+3V3", "+12V": "power:+12V"}
NC = "NC"

R0603 = "Resistor_SMD:R_0603_1608Metric"
C0603 = "Capacitor_SMD:C_0603_1608Metric"
C0805 = "Capacitor_SMD:C_0805_2012Metric"
SOT23 = "Package_TO_SOT_SMD:SOT-23"
LED0603 = "LED_SMD:LED_0603_1608Metric"
SOD123 = "Diode_SMD:D_SOD-123"
SMA = "Diode_SMD:D_SMA"
TB508 = "TerminalBlock_Phoenix:TerminalBlock_Phoenix_MKDS-1,5-{n}-5.08_1x0{n}_P5.08mm_Horizontal"
TB35 = "TerminalBlock_Phoenix:TerminalBlock_Phoenix_PT-1,5-{n}-3.5-H_1x0{n}_P3.50mm_Horizontal"
LED0805 = "LED_SMD:LED_0805_2012Metric"

# Every part is an LCSC part number, so JLCPCB can assemble the whole board (checked in
# stock on 2026-12-06; "basic" parts carry no JLCPCB feeder fee). Passives by value and
# footprint here; everything else on its Part below.
PASSIVES = {   # (value, footprint): (LCSC, MPN, manufacturer)
    ("150R 1%", R0603): ("C22808", "0603WAF1500T5E", "UNI-ROYAL"),
    ("15k", R0603): ("C22809", "0603WAF1502T5E", "UNI-ROYAL"),
    ("10k", R0603): ("C25804", "0603WAF1002T5E", "UNI-ROYAL"),
    ("1k", R0603): ("C21190", "0603WAF1001T5E", "UNI-ROYAL"),
    ("100R", R0603): ("C22775", "0603WAF1000T5E", "UNI-ROYAL"),
    ("4k7", R0603): ("C23162", "0603WAF4701T5E", "UNI-ROYAL"),
    ("100k", R0603): ("C25803", "0603WAF1003T5E", "UNI-ROYAL"),
    ("22k", R0603): ("C31850", "0603WAF2202T5E", "UNI-ROYAL"),
    ("5k1", R0603): ("C23186", "0603WAF5101T5E", "UNI-ROYAL"),
    ("2k2", R0603): ("C4190", "0603WAF2201T5E", "UNI-ROYAL"),
    ("47k", R0603): ("C25819", "0603WAF4702T5E", "UNI-ROYAL"),
    ("100n", C0603): ("C14663", "CC0603KRX7R9BB104", "YAGEO"),
    ("10n", C0603): ("C57112", "0603B103K500NT", "FH"),
    ("1u", C0603): ("C15849", "CL10A105KB8NNNC", "Samsung"),
    ("10u", C0805): ("C15850", "CL21A106KAYNNNE", "Samsung"),
    ("22u", C0805): ("C45783", "CL21A226MAQNNNE", "Samsung"),
}


class Part:
    def __init__(self, ref, lib_id, value, fp, nets, mpn="", mfr="", lcsc="", hide_value=False):
        self.ref, self.lib_id, self.value, self.fp = ref, lib_id, value, fp
        self.nets = nets  # pin number -> net name (NC = no connect)
        if not lcsc and (value, fp) in PASSIVES:
            lcsc, mpn, mfr = PASSIVES[(value, fp)]
        self.mpn, self.mfr, self.lcsc = mpn, mfr, lcsc
        self.hide_value = hide_value


def R(ref, value, a, b, fp=R0603, **kw):
    return Part(ref, "Device:R", value, fp, {"1": a, "2": b}, **kw)


def C(ref, value, a, b, fp=C0603, **kw):
    return Part(ref, "Device:C", value, fp, {"1": a, "2": b}, **kw)


def LED(ref, value, k, a, fp=LED0603, lcsc="C2286", mpn="KT-0603R"):
    return Part(ref, "Device:LED", value, fp, {"1": k, "2": a}, mpn=mpn, mfr="Hubei KENTO", lcsc=lcsc)


def D4148(ref, k, a):
    return Part(ref, "Diode:1N4148W", "1N4148W", SOD123, {"1": k, "2": a}, mpn="1N4148W", mfr="ST(Semtech)",
                lcsc="C81598")


def NFET(ref, g, s, d):
    return Part(ref, "Transistor_FET:AO3400A", "AO3400A", SOT23, {"1": g, "2": s, "3": d},
                mpn="AO3400A", mfr="Alpha & Omega", lcsc="C20917")


# Relay:Relay_SPDT trips a lib_symbol_mismatch warning in KiCad 10; FINDER-40.31 has the
# same EN 50005 pins (A1/A2 coil, 11 COM, 12 NC, 14 NO) as the RT1 footprint used here.
RELAY = "Relay:FINDER-40.31"


def FLAG(net):
    return Part("#FLG", "power:PWR_FLAG", "PWR_FLAG", "", {"1": net})


def TP(ref, net):
    return Part(ref, "Connector:TestPoint", net, "TestPoint:TestPoint_Pad_D1.5mm", {"1": net})


def opto_input(n, name, ref0):
    """One 12 V wetted input: a contact from the terminal to GND lights the opto."""
    a, t, gpio = f"{name}_A", f"{name}_T", f"IN_{name}"
    return [
        R(f"R{ref0}", "2k2", "+12V", a),
        Part(f"U{n}", "Isolator:LTV-357T", "LTV-357T", "Package_SO:SO-4_4.4x3.6mm_P2.54mm",
             {"1": a, "2": t, "3": "GND", "4": gpio}, mpn="LTV-357T-C", mfr="Lite-On", lcsc="C119091"),
        D4148(f"D{2 * n + 2}", a, t),
        Part(f"D{2 * n + 3}", "Diode:SMAJ15A", "SMAJ15A", SMA, {"1": t, "2": "GND"}, mpn="SMAJ15A", mfr="MDD",
             lcsc="C113958"),
        R(f"R{ref0 + 1}", "10k", "+3V3", gpio),
    ]


# Sheets: (file, title, notes for the sheet, [columns]); a column is
# (x, width, [blocks]); a block is (title, [parts], note).
SHEETS = [
    ("mains.kicad_sch", "Mains and motor", [
        (20, 190, [
            ("Mains in, fuse, surge, 12 V supply", [
                Part("J1", "Connector:Screw_Terminal_01x03", "MAINS IN (1 L, 2 N, 3 N motor)", TB508.format(n=3),
                     {"1": "AC_L_IN", "2": "AC_N", "3": "AC_N"}, mpn="MKDS 1,5/3-5,08 (1729131)", mfr="Phoenix Contact",
                     lcsc="C91154"),
                Part("F1", "Device:Fuse", "T3.15A 5x20", "door_controller:Fuseholder_5x20mm_XFCN_BLX-A-B",
                     {"1": "AC_L_IN", "2": "AC_L"}, mpn="BLX-A-B; fuse 02183.15MXP (LCSC C142708) goes in by hand",
                     mfr="XFCN", lcsc="C41371862"),
                Part("RV1", "Device:Varistor", "14D471K", "Varistor:RV_Disc_D15.5mm_W5.9mm_P7.5mm",
                     {"1": "AC_L", "2": "AC_N"}, mpn="14D471K", mfr="RUILON", lcsc="C8852"),
                R("R1", "10R 2W fusible", "AC_L_PSU", "AC_L",
                  fp="door_controller:R_Axial_DIN0414_L11.9mm_D4.5mm_P7.62mm_Vertical_TightCourtyard",
                  mpn="FKN2WSJT-52-10R", mfr="YAGEO", lcsc="C1394194"),
                Part("PS1", "Converter_ACDC:IRM-05-12", "IRM-05-12",
                     "Converter_ACDC:Converter_ACDC_MeanWell_IRM-05-xx_THT",
                     {"1": "AC_N", "2": "AC_L_PSU", "3": "GND", "4": "+12V"}, mpn="IRM-05-12", mfr="Mean Well",
                     lcsc="C6640067"),
                FLAG("AC_L_PSU"), FLAG("AC_N"),
            ], "Nets named AC_* carry mains. Keep at least 6 mm, plus a milled slot, between them\n"
               "and the low-voltage side, and at least 3 mm between AC_* nets.\n"
               "PE does not go through the board: join mains PE and motor PE with a lever connector.\n"
               "PS1 is the isolation barrier (reinforced). R1 protects the supply's input.\n"
               "Both neutrals land on J1 (2: incoming N, 3: the motor's blue wire), so N stays local."),
            ("Motor current sensing", [
                Part("T1", "Device:Transformer_1P_1S", "ZMCT103C", "door_controller:CT_ZMCT103C_PrimaryLoop",
                     {"1": "AC_L_CT", "2": "AC_L", "3": "CT_A", "4": "CT_B"}, mpn="ZMCT103C", mfr="Zeming",
                     lcsc="C94571"),
                R("R2", "150R 1%", "CT_A", "CT_B"),
                R("R3", "15k", "+3V3", "CT_B"),
                R("R4", "10k", "CT_B", "GND"),
                C("C1", "10u", "CT_B", "GND", fp=C0805),
                R("R5", "1k", "CT_A", "CT_ADC"),
                C("C2", "10n", "CT_ADC", "GND"),
            ], "T1's primary is an insulated wire loop between pads 1 and 2, through the CT's hole.\n"
               "The supply is tapped before T1, so T1 only sees motor current (relays or override).\n"
               "R2 = 150 R: 1 A in the motor = 0.15 V RMS on CT_ADC, around a 1.32 V bias; 5 A max.\n"
               "Firmware samples CT_ADC at a few kHz (ADC1, works with Wi-Fi on) and takes the RMS."),
        ]),
        (220, 190, [
            ("Motor relays with interlock, manual override", [
                Part("J3", "Connector:Screw_Terminal_01x04", "OVERRIDE (1 L, 2 RET, 3 UP, 4 DN)", TB508.format(n=4),
                     {"1": "AC_L_CT", "2": "AC_L_RLY", "3": "AC_MOTOR_UP", "4": "AC_MOTOR_DOWN"},
                     mpn="MKDS 1,5/4-5,08 (1729144)", mfr="Phoenix Contact", lcsc="C457190"),
                Part("K1", RELAY, "RT314012 (UP)", "Relay_THT:Relay_SPDT_Schrack-RT1-16A-FormC_RM5mm",
                     {"A1": "+12V", "A2": "K1_COIL", "11": "AC_L_RLY", "14": "AC_MOTOR_UP", "12": "AC_K1_NC"},
                     mpn="RT314012", mfr="TE Connectivity", lcsc="C1524780"),
                Part("K2", RELAY, "RT314012 (DOWN)", "Relay_THT:Relay_SPDT_Schrack-RT1-16A-FormC_RM5mm",
                     {"A1": "+12V", "A2": "K2_COIL", "11": "AC_K1_NC", "14": "AC_MOTOR_DOWN", "12": NC},
                     mpn="RT314012", mfr="TE Connectivity", lcsc="C1524780"),
                Part("J2", "Connector:Screw_Terminal_01x03", "MOTOR (1 UP, 2 empty, 3 DOWN)", TB508.format(n=3),
                     {"1": "AC_MOTOR_UP", "2": NC, "3": "AC_MOTOR_DOWN"}, mpn="MKDS 1,5/3-5,08 (1729131)",
                     mfr="Phoenix Contact", lcsc="C91154"),
            ], "Interlock: K2 only gets L through K1's NC contact, so UP and DOWN are never both live,\n"
               "whatever the firmware or a failed driver does. If both relays are on, UP wins.\n"
               "Override buttons (off board): two mains-rated 22 mm pushbuttons, each 1 NO + 1 NC.\n"
               "   J3-1 OVR L -> UP COM      UP NO -> J3-3 OVR UP      UP NC -> DOWN COM\n"
               "   DOWN NO -> J3-4 OVR DN    DOWN NC -> J3-2 OVR RET\n"
               "Pressing a button cuts L from the relays and drives the motor directly.\n"
               "Without buttons, put a wire link between J3-1 and J3-2.\n"
               "The motor capacitor puts up to ~2x mains across an open contact: relay contacts handle it.\n"
               "J2's middle position is empty: the two motor wires (up to ~2x mains apart) sit 10 mm\n"
               "apart. The motor's N goes to J1-3."),
            ("Relay drivers", [
                R("R6", "100R", "RELAY_UP", "K1_G"),
                R("R7", "10k", "K1_G", "GND"),
                NFET("Q1", "K1_G", "GND", "K1_COIL"),
                D4148("D1", "+12V", "K1_COIL"),
                R("R8", "4k7", "+12V", "K1_LED"),
                LED("D2", "red UP", "K1_COIL", "K1_LED"),
                R("R9", "100R", "RELAY_DOWN", "K2_G"),
                R("R10", "10k", "K2_G", "GND"),
                NFET("Q2", "K2_G", "GND", "K2_COIL"),
                D4148("D3", "+12V", "K2_COIL"),
                R("R11", "4k7", "+12V", "K2_LED"),
                LED("D4", "red DOWN", "K2_COIL", "K2_LED"),
            ], "Gate pull-downs hold the relays off while the ESP32 boots. GPIO4 and GPIO5 have no\n"
               "internal pull-up at reset (GPIO6 does, so it isn't used for a relay).\n"
               "Coils run from +12 V only: on USB power alone the relays can't pull in."),
        ]),
    ]),
    ("power.kicad_sch", "Power", [
        (20, 190, [
            ("12 V rail", [
                C("C3", "470u 25V", "+12V", "GND", fp="Capacitor_THT:CP_Radial_D10.0mm_P5.00mm",
                  mpn="25YXJ470M10X12.5", mfr="Rubycon", lcsc="C88740"),
                C("C4", "100n", "+12V", "GND"),
                R("R12", "100k", "+12V", "VSENSE"),
                R("R13", "22k", "VSENSE", "GND"),
                C("C5", "100n", "VSENSE", "GND"),
                Part("F3", "Device:Polyfuse", "200mA hold", "Fuse:Fuse_1206_3216Metric",
                     {"1": "+12V", "2": "+12V_EXT"}, mpn="SMD1206P020TF", mfr="RUILON", lcsc="C20984"),
                TP("TP1", "+12V"),
                TP("TP3", "GND"),
            ], "VSENSE: 12 V -> 2.16 V on IO1. No 12 V = running from USB only.\n"
               "12 V falling = mains lost: C3 keeps the ESP32 up long enough to save the position.\n"
               "+12V_EXT (fused by F3) powers photocells and sensors on the terminals."),
        ]),
        (220, 190, [
            ("3.3 V buck, from 12 V or USB", [
                Part("D5", "Device:D_Schottky", "SS14", SMA, {"1": "VIN_BUCK", "2": "+12V"}, mpn="SS14", mfr="MDD",
                     lcsc="C2480"),
                Part("D6", "Device:D_Schottky", "SS14", SMA, {"1": "VIN_BUCK", "2": "VBUS"}, mpn="SS14", mfr="MDD",
                     lcsc="C2480"),
                C("C6", "10u", "VIN_BUCK", "GND", fp=C0805),
                C("C7", "100n", "VIN_BUCK", "GND"),
                # AP63301: the adjustable AP6330x (AP63203 is out of stock); same pins, FB set by R31/R32.
                # KiCad has no AP6330x symbol; AP63200WU is the adjustable AP632xx with the same pins.
                Part("U2", "Regulator_Switching:AP63200WU", "AP63301WU-7", "Package_TO_SOT_SMD:TSOT-23-6",
                     {"1": "BUCK_FB", "2": "VIN_BUCK", "3": "VIN_BUCK", "4": "GND", "5": "BUCK_SW", "6": "BUCK_BST"},
                     mpn="AP63301WU-7", mfr="Diodes Inc.", lcsc="C2158003"),
                R("R31", "47k", "BUCK_FB", "+3V3"),
                R("R32", "15k", "BUCK_FB", "GND"),
                C("C8", "100n", "BUCK_BST", "BUCK_SW"),
                Part("L1", "Device:L", "6.8u", "Inductor_SMD:L_Changjiang_FNR4030S",
                     {"1": "BUCK_SW", "2": "+3V3"}, mpn="FNR4030S6R8MT", mfr="Changjiang", lcsc="C167876"),
                C("C9", "22u", "+3V3", "GND", fp=C0805),
                C("C10", "22u", "+3V3", "GND", fp=C0805),
                TP("TP2", "+3V3"),
                FLAG("VIN_BUCK"), FLAG("+3V3"),
            ], "D5/D6: the buck runs from 12 V or from USB (about 4.6 V after D6). USB never reaches\n"
               "the 12 V rail, so flashing over USB can't move the door.\n"
               "U2 = AP63301 (500 kHz, FB 0.8 V): 0.8 V x (1 + 47k / 15k) = 3.31 V."),
        ]),
    ]),
    ("mcu.kicad_sch", "MCU, radio, USB", [
        (20, 230, [
            ("ESP32-C3 module", [
                Part("U1", "RF_Module:ESP32-C3-WROOM-02", "ESP32-C3-WROOM-02-N4", "RF_Module:ESP32-C3-WROOM-02",
                     {"1": "+3V3", "2": "EN", "18": "CT_ADC", "17": "VSENSE", "16": "PHOTO_TX_EN",
                      "15": "RF_DATA", "3": "RELAY_UP", "4": "RELAY_DOWN", "5": "IN_OPEN", "6": "IN_CLOSE",
                      "7": "LED_STATUS", "8": "BOOT", "10": "IN_PHOTO", "13": "USB_DN", "14": "USB_DP",
                      "11": "IN_AUX", "12": "TXD", "9": "GND", "19": "GND"},
                     mpn="ESP32-C3-WROOM-02-N4", mfr="Espressif", lcsc="C2934560"),
                C("C11", "10u", "+3V3", "GND", fp=C0805),
                C("C12", "100n", "+3V3", "GND"),
                R("R14", "10k", "+3V3", "EN"),
                C("C13", "1u", "EN", "GND"),
                Part("SW2", "Switch:SW_Push", "RESET", "Button_Switch_SMD:SW_Push_1P1T_XKB_TS-1187A",
                     {"1": "EN", "2": "GND"}, mpn="TS-1187A-B-A-B", mfr="XKB", lcsc="C318884"),
                R("R15", "10k", "+3V3", "BOOT"),
                Part("SW1", "Switch:SW_Push", "BOOT / LEARN", "Button_Switch_SMD:SW_Push_1P1T_XKB_TS-1187A",
                     {"1": "BOOT", "2": "GND"}, mpn="TS-1187A-B-A-B", mfr="XKB", lcsc="C318884"),
                R("R16", "10k", "+3V3", "PHOTO_TX_EN"),
                R("R17", "10k", "+3V3", "LED_STATUS"),
                R("R18", "1k", "+3V3", "LED_A"),
                LED("D7", "green STATUS", "LED_STATUS", "LED_A", fp=LED0805, lcsc="C2297", mpn="KT-0805G"),
                TP("TP4", "TXD"),
            ], "IO0 CT_ADC (ADC1)    IO1 VSENSE (ADC1)   IO2 PHOTO_TX_EN     IO3 RF_DATA\n"
               "IO4 RELAY_UP         IO5 RELAY_DOWN      IO6 IN_OPEN         IO7 IN_CLOSE\n"
               "IO8 LED_STATUS       IO9 BOOT / LEARN    IO10 IN_PHOTO       IO20 IN_AUX\n"
               "IO18/IO19 USB        IO21 TXD (boot log, test point)\n"
               "Strapping pins IO2, IO8, IO9 are pulled up and nothing on them pulls low at boot.\n"
               "SW1 is the learn button, like the NodeMCU's FLASH button; hold it at reset to flash.\n"
               "Keep copper away from under the module's antenna; put it at the board edge."),
        ]),
        (260, 150, [
            ("USB-C (flashing, logs)", [
                Part("J7", "Connector:USB_C_Receptacle_USB2.0_16P", "USB-C", "Connector_USB:USB_C_Receptacle_HRO_TYPE-C-31-M-12",
                     {"A4": "VBUS", "A9": "VBUS", "B4": "VBUS", "B9": "VBUS", "A5": "CC1", "B5": "CC2",
                      "A6": "USB_DP", "B6": "USB_DP", "A7": "USB_DN", "B7": "USB_DN", "A8": NC, "B8": NC,
                      "A1": "GND", "B1": "GND", "A12": "GND", "B12": "GND", "SH": "GND"},
                     mpn="TYPE-C-31-M-12", mfr="Korean Hroparts", lcsc="C165948"),
                R("R19", "5k1", "CC1", "GND"),
                R("R20", "5k1", "CC2", "GND"),
                # SRV05-4: JLCPCB "preferred" part (no feeder fee); same pins as a USBLC6-2SC6
                Part("U7", "Power_Protection:SRV05-4", "SRV05-4", "Package_TO_SOT_SMD:SOT-23-6",
                     {"1": "USB_DP", "6": "USB_DP", "3": "USB_DN", "4": "USB_DN", "5": "VBUS", "2": "GND"},
                     mpn="SRV05-4-P-T7", mfr="ProTek Devices", lcsc="C85364"),
            ], "The ESP32-C3's own USB: no USB-serial chip.\n"
               "PS1 isolates this from mains; still, flash with mains off."),
            ("433 MHz receiver", [
                Part("J8", "Connector:Conn_01x04_Socket", "WL101-341 / RX470-4", "Connector_PinSocket_2.54mm:PinSocket_1x04_P2.54mm_Vertical",
                     {"1": "+3V3_RF", "2": "RF_DATA", "3": "RF_DATA", "4": "GND"},
                     mpn="2.54-1*4PFemale", mfr="BOOMELE", lcsc="C2718488"),
                Part("FB1", "Device:FerriteBead_Small", "600R@100MHz", "Inductor_SMD:L_0603_1608Metric",
                     {"1": "+3V3", "2": "+3V3_RF"}, mpn="GZ1608D601TF", mfr="Sunlord", lcsc="C1002"),
                C("C14", "10u", "+3V3_RF", "GND", fp=C0805),
                C("C15", "100n", "+3V3_RF", "GND"),
            ], "Socket order VCC, DATA, DATA, GND from pin 1; a module with GND, DATA, DATA, VCC plugs in reversed.\n"
               "Antenna: 17.3 cm wire on the module's ANT pad. Place this end of the board\n"
               "farthest from the relays and PS1; the box must be plastic."),
            ("Mounting", [
                Part("H1", "Mechanical:MountingHole", "M3", "MountingHole:MountingHole_3.2mm_M3", {}),
                Part("H2", "Mechanical:MountingHole", "M3", "MountingHole:MountingHole_3.2mm_M3", {}),
                Part("H3", "Mechanical:MountingHole", "M3", "MountingHole:MountingHole_3.2mm_M3", {}),
                Part("H4", "Mechanical:MountingHole", "M3", "MountingHole:MountingHole_3.2mm_M3", {}),
            ], "Holes near mains copper need the same clearance as the mains nets."),
        ]),
    ]),
    ("inputs.kicad_sch", "Inputs and photocell", [
        (20, 190, [
            ("Wall button: OPEN", opto_input(3, "OPEN", 21), ""),
            ("Wall button: CLOSE", opto_input(4, "CLOSE", 23), ""),
            ("Photocell (NC contact)", opto_input(5, "PHOTO", 25), ""),
            ("AUX input", opto_input(6, "AUX", 27), ""),
        ]),
        (220, 190, [
            ("Terminals", [
                Part("J4", "Connector:Screw_Terminal_01x03", "WALL (1 OPEN, 2 CLOSE, 3 GND)", TB35.format(n=3),
                     {"1": "OPEN_T", "2": "CLOSE_T", "3": "GND"}, mpn="PT 1,5/3-3,5-H (1984620)", mfr="Phoenix Contact",
                     lcsc="C3816291"),
                Part("J5", "Connector:Screw_Terminal_01x04", "PHOTOCELL (1 +12V, 2 TX+, 3 GND, 4 NC contact)",
                     TB35.format(n=4), {"1": "+12V_EXT", "2": "PHOTO_TX", "3": "GND", "4": "PHOTO_T"},
                     mpn="XY350V-3.5-4P", mfr="Xinlaiya", lcsc="C557656"),
                Part("J6", "Connector:Screw_Terminal_01x03", "AUX (1 IN, 2 GND, 3 +12V)", TB35.format(n=3),
                     {"1": "AUX_T", "2": "GND", "3": "+12V_EXT"}, mpn="PT 1,5/3-3,5-H (1984620)", mfr="Phoenix Contact",
                     lcsc="C3816291"),
            ], "Each input: 12 V through 2k2 and the opto's LED to the terminal. A contact (or an\n"
               "open-collector output) from the terminal to GND turns it on with 5 mA, and the\n"
               "GPIO reads LOW. The TVS and the reverse diode protect against surges and wrong wiring.\n"
               "One wall button only: wire it to OPEN or CLOSE; cycle mode works from either.\n"
               "PHOTO: wire the receiver's NC contact. Open (beam broken, cable cut, no power)\n"
               "counts as blocked. Most garage photocells run on 12-24 V AC/DC."),
            ("Photocell transmitter switch (self-test)", [
                NFET("Q3", "PHOTO_TX_EN", "GND", "PTX_PULL"),
                R("R29", "10k", "PTX_G", "PTX_PULL"),
                R("R30", "10k", "+12V_EXT", "PTX_G"),
                Part("Q4", "Transistor_FET:AO3401A", "AO3401A", SOT23,
                     {"1": "PTX_G", "2": "+12V_EXT", "3": "PHOTO_TX"}, mpn="AO3401A", mfr="Alpha & Omega",
                     lcsc="C15127"),
            ], "PHOTO_TX_EN high (default, IO2's strap pull-up) powers the transmitter on J5-2.\n"
               "Before closing, the firmware switches it off and expects the input to open:\n"
               "that proves the receiver's contact isn't stuck. R29/R30 keep Q4's gate at -6 V."),
        ]),
    ]),
]

ROOT_NOTE = """Door controller: one board for the shutter motor, replacing the NodeMCU, the USB adapter and both SSRs.

  Supply:  230 V in -> F1 -> RV1 -> R1 -> PS1 (IRM-05-12, isolated) -> +12V -> buck -> +3V3 -> ESP32-C3
  Motor:   after F1 -> T1 (current sensing) -> override buttons (J3) -> K1 / K2 (interlocked) -> motor (J2)

  ESP32-C3-WROOM-02: Wi-Fi, OTA, Home Assistant; 433 MHz receiver for the Smilo remotes;
  USB-C for the first flash and logs; inputs for wall buttons (OPEN, CLOSE), a photocell and one AUX input.

Design notes and the parts list: hardware/README.md
This is a generated first draft (hardware/tools/gen_schematic.py): every pin has a wire and a net label.
Nets named AC_* are mains."""

SHEET_POS = [(30, 120), (110, 120), (190, 120), (270, 120)]

# ------------------------------------------------------------------- geometry

STUB = 2.54
GRID = 2.54
CHAR = 1.1  # rough text width per character at 1.27 mm


def snap_up(v, g=GRID):
    return round(math.ceil(round(v / g, 6)) * g, 4)


def r4(v):
    return round(v + 0.0, 4)


def outward(ang):
    """Pin angle points from the connection point into the body; return the outward screen direction."""
    a = int(round(ang)) % 360
    return {0: (-1, 0), 180: (1, 0), 90: (0, 1), 270: (0, -1)}[a]


class Placed:
    """A part with its geometry relative to its origin."""

    def __init__(self, part, libs, global_nets):
        self.part = part
        self.lib_pins = libs.pins(part.lib_id)
        self.body = libs.body(part.lib_id)
        self.global_nets = global_nets
        self.ends = []  # (pin point, outward dir, net)
        seen = {}
        for p in self.lib_pins:
            if p["num"] not in part.nets:
                raise SystemExit(f"{part.ref}: pin {p['num']} ({p['name']}) has no net")
            key = (r4(p["x"]), r4(p["y"]))
            net = part.nets[p["num"]]
            if key in seen:
                if seen[key] != net:
                    raise SystemExit(f"{part.ref}: stacked pins at {key} on {seen[key]} and {net}")
                continue
            seen[key] = net
            self.ends.append((key, outward(p["ang"]), net))
        self.ends = self._stagger(self.ends)
        extra = set(part.nets) - {p["num"] for p in self.lib_pins}
        if extra:
            raise SystemExit(f"{part.ref}: no such pins {sorted(extra)}")
        self.texts = self._texts()
        self.bbox = self._bbox()

    def _label_len(self, net):
        if net == NC:
            return 0
        if net in POWER:
            return 4.5
        return len(net) * CHAR + (3.5 if net in self.global_nets else 1.0)

    def _stagger(self, ends):
        """Pins 2.54 mm apart on one side get alternating short and long wires, so their
        labels don't collide. Returns (point, direction, net, wire length)."""
        out, sides = [], {}
        for pt, d, net in ends:
            side = pt[0] if d[0] else pt[1]  # pins on one side share this coordinate
            sides.setdefault((d, side), []).append((pt, d, net))
        for (d, _), group in sides.items():
            k = 1 if d[0] else 0  # coordinate along the side
            group.sort(key=lambda e: e[0][k])
            runs = []
            for e in group:
                if runs and e[0][k] - runs[-1][-1][0][k] <= 2.541:
                    runs[-1].append(e)
                else:
                    runs.append([e])
            for run in runs:
                longest = max(self._label_len(net) for i, (_, _, net) in enumerate(run) if i % 2 == 0)
                long_wire = snap_up(STUB + longest + 2.54)
                for i, (pt, d2, net) in enumerate(run):
                    out.append((pt, d2, net, STUB if i % 2 == 0 or len(run) < 2 else long_wire))
        return out

    def _texts(self):
        """(field, dx, dy, justify) for Reference and Value."""
        x0, y0, x1, y1 = self.body
        dirs = {d for _, d, _, _ in self.ends}
        p = self.part
        is_power = p.lib_id.startswith("power:")
        if is_power:
            return [("Value", 0, 0, "center")]
        if not self.ends:  # mounting hole
            return [("Reference", x1 + 1.27, -0.6, "left"), ("Value", x1 + 1.27, 1.4, "left")]
        if (-1, 0) not in dirs and (1, 0) not in dirs:
            return [("Reference", x1 + 1.27, -1.0, "left"), ("Value", x1 + 1.27, 1.6, "left")]
        top_x = [pt[0] for pt, d, _, _ in self.ends if d == (0, -1)]
        bot_x = [pt[0] for pt, d, _, _ in self.ends if d == (0, 1)]
        rx = (max(top_x) + 1.27) if top_x else x0
        vx = (max(bot_x) + 1.27) if bot_x else x0
        return [("Reference", rx, y0 - 1.27, "left"), ("Value", vx, y1 + 2.2, "left")]

    def text_value(self, field):
        return self.part.ref if field == "Reference" else self.part.value

    def _bbox(self):
        x0, y0, x1, y1 = self.body
        xs, ys = [x0, x1], [y0, y1]
        for (px, py), (dx, dy), net, stub in self.ends:
            xs.append(px)
            ys.append(py)
            if net == NC:
                continue
            ex, ey = px + dx * stub, py + dy * stub
            L = self._label_len(net)
            xs += [ex + dx * L, ex]
            ys += [ey + dy * L, ey]
            if dx:  # horizontal label: some height
                ys += [ey - 1.5, ey + 1.0]
            else:
                xs += [ex - 1.5, ex + 1.0]
        for field, tx, ty, just in self.texts:
            w = len(self.text_value(field)) * CHAR
            if just == "left":
                xs += [tx, tx + w]
            else:
                xs += [tx - w / 2, tx + w / 2]
            ys += [ty - 1.3, ty + 0.4]
        return (min(xs), min(ys), max(xs), max(ys))


# -------------------------------------------------------------------- writer


class SheetWriter:
    def __init__(self, libs, path, counters, global_nets):
        self.libs = libs
        self.path = path  # instance path, e.g. /root/sheet
        self.items = []
        self.used = {}
        self.counters = counters
        self.global_nets = global_nets
        self.max_x = self.max_y = 0

    def lib_symbol(self, lib_id):
        if lib_id not in self.used:
            self.used[lib_id] = self.libs.flat(lib_id)

    def text(self, s, x, y, size=1.27, bold=False, key=None):
        self.items.append([A("text"), s, [A("exclude_from_sim"), A("no")], [A("at"), x, y, 0],
                           [A("effects"), font(size, bold), [A("justify"), A("left"), A("top")]],
                           [A("uuid"), uid(self.path, "text", key or s)]])

    def rect(self, x0, y0, x1, y1, key):
        self.items.append([A("rectangle"), [A("start"), x0, y0], [A("end"), x1, y1],
                           [A("stroke"), [A("width"), 0.254], [A("type"), A("dash")]],
                           [A("fill"), [A("type"), A("none")]], [A("uuid"), uid(self.path, "rect", key)]])

    def wire(self, x0, y0, x1, y1):
        self.items.append([A("wire"), [A("pts"), [A("xy"), x0, y0], [A("xy"), x1, y1]],
                           [A("stroke"), [A("width"), 0], [A("type"), A("default")]],
                           [A("uuid"), uid(self.path, "wire", x0, y0, x1, y1)]])

    def label(self, net, x, y, d):
        ang = {(1, 0): 0, (-1, 0): 180, (0, -1): 90, (0, 1): 270}[d]
        just = A("left") if ang in (0, 90) else A("right")
        u = uid(self.path, "label", net, x, y)
        if net in self.global_nets:
            self.items.append([A("global_label"), net, [A("shape"), A("passive")], [A("at"), x, y, ang],
                               [A("fields_autoplaced"), A("yes")],
                               [A("effects"), font(), [A("justify"), just]], [A("uuid"), u],
                               [A("property"), "Intersheetrefs", "${INTERSHEET_REFS}", [A("at"), x, y, 0],
                                [A("hide"), A("yes")], [A("effects"), font(), [A("justify"), A("left")]]]])
        else:
            self.items.append([A("label"), net, [A("at"), x, y, ang], [A("fields_autoplaced"), A("yes")],
                               [A("effects"), font(), [A("justify"), just, A("bottom")]], [A("uuid"), u]])

    def symbol(self, part, x, y, ang=0, texts=None, ref=None):
        lib_id = part.lib_id
        self.lib_symbol(lib_id)
        ref = ref or part.ref
        is_power = lib_id.startswith("power:")
        u = uid(self.path, "sym", ref)
        props = []

        def prop(name, value, px, py, hide=False, just=None, pang=0):
            eff = [A("effects"), font()]
            if just and just != "center":
                eff.append([A("justify"), A(just)])
            node = [A("property"), name, value, [A("at"), r4(px), r4(py), pang]]
            if hide:
                node.append([A("hide"), A("yes")])
            node.append(eff)
            props.append(node)

        # Field angles are relative to the symbol: on a symbol turned 90 or 270 degrees,
        # 90 reads horizontally.
        fang = 90 if ang in (90, 270) else 0
        tpos = {t[0]: t[1:] for t in (texts or [])}
        rx, ry, rj = tpos.get("Reference", (0, 0, None))
        prop("Reference", ref, x + rx, y + ry, hide=is_power or "Reference" not in tpos, just=rj, pang=fang)
        vx, vy, vj = tpos.get("Value", (0, 0, None))
        prop("Value", part.value, x + vx, y + vy, hide=part.hide_value or lib_id == "power:PWR_FLAG", just=vj,
             pang=fang)
        prop("Footprint", part.fp, x, y, hide=True)
        prop("Datasheet", "", x, y, hide=True)
        prop("Description", "", x, y, hide=True)
        if not is_power:
            for name, val in (("MPN", part.mpn), ("Manufacturer", part.mfr), ("LCSC", part.lcsc)):
                prop(name, val, x, y, hide=True)
        node = [A("symbol"), [A("lib_id"), lib_id], [A("at"), r4(x), r4(y), ang], [A("unit"), 1],
                [A("exclude_from_sim"), A("no")], [A("in_bom"), A("no") if is_power else A("yes")],
                [A("on_board"), A("no") if is_power else A("yes")], [A("dnp"), A("no")], [A("uuid"), u]]
        node += props
        for p in self.libs.pins(lib_id):
            node.append([A("pin"), p["num"], [A("uuid"), uid(u, "pin", p["num"])]])
        node.append([A("instances"), [A("project"), PROJECT,
                                       [A("path"), self.path, [A("reference"), ref], [A("unit"), 1]]]])
        self.items.append(node)

    def power(self, net, x, y, d):
        n = self.counters["pwr"] = self.counters["pwr"] + 1
        ref = "#PWR%03d" % n
        lib_id = POWER[net]
        if net == "GND":
            ang = {(0, 1): 0, (0, -1): 180, (1, 0): 90, (-1, 0): 270}[d]
        else:
            ang = {(0, -1): 0, (0, 1): 180, (-1, 0): 90, (1, 0): 270}[d]
        off = 4.6
        tx, ty = x + d[0] * off, y + d[1] * off
        if d[0]:
            tx += d[0] * len(net) * CHAR / 2
        elif d[1] > 0 and net != "GND":
            ty += 0.6
        part = Part(ref, lib_id, net, "", {})
        self.symbol(part, x, y, ang, texts=[("Value", tx - x, ty - y, "center")], ref=ref)

    def place(self, pl, ox, oy):
        part = pl.part
        ref = part.ref
        if ref == "#FLG":
            n = self.counters["flg"] = self.counters["flg"] + 1
            ref = "#FLG%02d" % n
        self.symbol(part, ox, oy, 0, texts=pl.texts, ref=ref)
        for (px, py), d, net, stub in pl.ends:
            x, y = r4(ox + px), r4(oy + py)
            if net == NC:
                self.items.append([A("no_connect"), [A("at"), x, y], [A("uuid"), uid(self.path, "nc", x, y)]])
                continue
            ex, ey = r4(x + d[0] * stub), r4(y + d[1] * stub)
            self.wire(x, y, ex, ey)
            if net in POWER:
                self.power(net, ex, ey, d)
            else:
                self.label(net, ex, ey, d)
        x0, y0, x1, y1 = pl.bbox
        self.max_x = max(self.max_x, ox + x1)
        self.max_y = max(self.max_y, oy + y1)

    def block(self, title, parts, note, x, y, width):
        pad, gap = 3.81, 5.08
        top = y + 7.0
        cx, cy, row_h = x + pad, top, 0.0
        placed = [Placed(p, self.libs, self.global_nets) for p in parts]
        bottom = top
        for pl in placed:
            bx0, by0, bx1, by1 = pl.bbox
            w = bx1 - bx0
            if cx + w > x + width - pad and cx > x + pad:
                cy += row_h + gap
                cx, row_h = x + pad, 0.0
            ox = snap_up(cx - bx0)
            oy = snap_up(cy - by0)
            self.place(pl, ox, oy)
            cx = ox + bx1 + gap
            row_h = max(row_h, oy + by1 - cy)
            bottom = max(bottom, oy + by1)
        if note:
            ny = snap_up(bottom + 3.0, 1.27)
            self.text(note, x + pad, ny, key=title + "note")
            bottom = ny + 2.1 * (note.count("\n") + 1)
            self.max_x = max(self.max_x, x + pad + max(len(l) for l in note.split("\n")) * 1.0)
        bottom = snap_up(bottom + pad, 1.27)
        self.rect(x, y, x + width, bottom, title)
        self.text(title, x + 1.27, y + 1.27, size=1.778, bold=True, key=title)
        self.max_x = max(self.max_x, x + width)
        self.max_y = max(self.max_y, bottom)
        return bottom


def paper_for(w, h):
    for name, pw, ph in (("A3", 420, 297), ("A2", 594, 420), ("A1", 841, 594)):
        if w <= pw - 10 and h <= ph - 40:
            return name
    return "A0"


def title_block(title, n):
    return [A("title_block"), [A("title"), title], [A("date"), DATE], [A("rev"), REV],
            [A("company"), "garage-door"],
            [A("comment"), 1, "Generated first draft - see hardware/README.md"]]


def write(path, tree):
    with open(path, "w") as f:
        f.write(dump(tree) + "\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--symbols", default="/usr/share/kicad/symbols")
    ap.add_argument("--out", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
    args = ap.parse_args()
    libs = Libs(args.symbols)

    # Nets used on more than one sheet need global labels.
    sheets_of = {}
    refs = set()
    for fname, _, cols in SHEETS:
        for _, _, blocks in cols:
            for _, parts, _ in blocks:
                for p in parts:
                    if p.ref != "#FLG":
                        if p.ref in refs:
                            raise SystemExit(f"duplicate reference {p.ref}")
                        refs.add(p.ref)
                    for net in p.nets.values():
                        sheets_of.setdefault(net, set()).add(fname)
    global_nets = {n for n, s in sheets_of.items() if len(s) > 1 and n not in POWER and n != NC}
    for n, s in sheets_of.items():
        count = sum(1 for _, _, cols in SHEETS for _, _, bl in cols for _, ps, _ in bl
                    for p in ps for v in p.nets.values() if v == n)
        if count < 2 and n != NC:
            raise SystemExit(f"net {n} has only one pin")

    root_uuid = uid("root")
    counters = {"pwr": 0, "flg": 0}
    root_items = []
    for i, (fname, title, cols) in enumerate(SHEETS):
        sheet_uuid = uid("sheet", fname)
        w = SheetWriter(libs, f"/{root_uuid}/{sheet_uuid}", counters, global_nets)
        for cx, cw, blocks in cols:
            y = 20.0
            for btitle, parts, note in blocks:
                y = w.block(btitle, parts, note, cx, y, cw) + 6.35
        paper = paper_for(w.max_x, w.max_y)
        tree = [A("kicad_sch"), [A("version"), 20250114], [A("generator"), "eeschema"],
                [A("generator_version"), "9.0"], [A("uuid"), uid("file", fname)], [A("paper"), paper],
                title_block(title, i + 2), [A("lib_symbols")] + list(w.used.values())] + w.items
        write(os.path.join(args.out, fname), tree)

        sx, sy = SHEET_POS[i]
        root_items.append([
            A("sheet"), [A("at"), sx, sy], [A("size"), 60.96, 20.32],
            [A("exclude_from_sim"), A("no")], [A("in_bom"), A("yes")], [A("on_board"), A("yes")],
            [A("dnp"), A("no")], [A("fields_autoplaced"), A("yes")],
            [A("stroke"), [A("width"), 0.1524], [A("type"), A("solid")]],
            [A("fill"), [A("color"), 0, 0, 0, 0.0]], [A("uuid"), sheet_uuid],
            [A("property"), "Sheetname", title, [A("at"), sx, r4(sy - 0.7116), 0],
             [A("effects"), font(), [A("justify"), A("left"), A("bottom")]]],
            [A("property"), "Sheetfile", fname, [A("at"), sx, r4(sy + 20.32 + 0.5884), 0],
             [A("effects"), font(), [A("justify"), A("left"), A("top")]]],
            [A("instances"), [A("project"), PROJECT, [A("path"), f"/{root_uuid}", [A("page"), str(i + 2)]]]],
        ])

    root = [A("kicad_sch"), [A("version"), 20250114], [A("generator"), "eeschema"],
            [A("generator_version"), "9.0"], [A("uuid"), root_uuid], [A("paper"), "A4"],
            title_block("Door controller", 1), [A("lib_symbols")]]
    root.append([A("text"), ROOT_NOTE, [A("exclude_from_sim"), A("no")], [A("at"), 20, 25, 0],
                 [A("effects"), font(), [A("justify"), A("left"), A("top")]], [A("uuid"), uid("rootnote")]])
    root += root_items
    root.append([A("sheet_instances"), [A("path"), "/", [A("page"), "1"]]])
    write(os.path.join(args.out, PROJECT + ".kicad_sch"), root)
    print(f"wrote {len(SHEETS) + 1} sheets, {len(refs)} parts, {len(global_nets)} global nets")


if __name__ == "__main__":
    main()
