#!/usr/bin/env python3
"""First placement of the door controller PCB (no tracks yet).

Runs in KiCad's Python (pcbnew). Reads the netlist exported from the
schematic, places every footprint at the position in PLACE below, assigns
the pads' nets, draws the board outline, the isolation slots and keep-out
areas, and writes door-controller.kicad_pcb.

A bootstrap tool like gen_schematic.py: once the board is edited in KiCad,
the .kicad_pcb is the source; don't run this again over hand edits.
hardware/tools/render.sh runs it in the kicad/kicad Docker image.

Coordinates are millimetres from the board's top-left corner, y down.
Rotation is in degrees, counter-clockwise as seen from the top.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gen_schematic import find, get, parse  # noqa: E402

import pcbnew  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
HW = os.path.dirname(HERE)
FP_DIR = os.environ.get("KICAD_FOOTPRINTS", "/usr/share/kicad/footprints")

W, H = 124.0, 95.0      # board size
ORIGIN = (50.0, 50.0)   # where the board's top-left corner sits on the page
CORNER_R = 3.0

# Mains (AC_* nets) live in the top-left: y < 40 for x < 90. Everything else is
# low voltage. The parts that cross the line (PS1, T1, K1, K2) get a milled
# slot under them, and an isolation band keeps tracks, vias and pours out.
BAND_Y = (36.5, 43.5)
BAND_X = (86.5, 93.5)
SLOTS = [  # x0, y0, x1, y1
    (4.0, 39.0, 27.0, 41.0),    # under PS1, between its AC and DC pins
    (31.0, 39.0, 47.0, 41.0),   # under T1, between the mains loop and the secondary
    (53.0, 39.0, 80.0, 41.0),   # under K1 and K2, between contacts and coils
]

# Rotation conventions (checked against the pads):
#   PS1 270: AC pins up, DC pins down.  K1/K2 90: contacts up, coil down.
#   T1 0: mains loop pads up.  J7 90: USB opening to the right edge.
#   Terminal blocks: 0 has the wire entry at the bottom edge, 180 at the top edge.
PLACE = {
    # ---- mains
    "J1": (17.08, 7.0, 180),    # MAINS IN; 180 puts the wire entry on the top edge
    "RV1": (30.0, 4.5, 0),
    "F1": (9.0, 18.0, 0),
    "R1": (38.0, 13.5, 270),
    "PS1": (17.0, 28.0, 270),
    "T1": (33.0, 46.0, 0),
    "J3": (65.24, 7.0, 180),    # OVERRIDE
    "J2": (83.16, 7.0, 180),    # MOTOR
    "K1": (62.0, 48.0, 90),
    "K2": (79.0, 48.0, 90),
    # ---- relay drivers, under each relay's coil
    "D1": (58.25, 52.5, 180), "Q1": (55.0, 56.5, 0), "R6": (51.0, 55.5, 90), "R7": (51.0, 59.0, 90),
    "R8": (60.5, 56.0, 90), "D2": (60.5, 59.5, 90),
    "D3": (75.25, 52.5, 180), "Q2": (72.0, 56.5, 0), "R9": (68.0, 55.5, 90), "R10": (68.0, 59.0, 90),
    "R11": (77.5, 56.0, 90), "D4": (77.5, 59.5, 90),
    # ---- current transformer burden, bias and filter
    "R2": (38.9, 56.5, 0), "R3": (34.0, 59.5, 0), "R4": (34.0, 62.0, 0), "C1": (38.5, 61.0, 90),
    "R5": (43.0, 59.5, 0), "C2": (43.0, 62.0, 0),
    # ---- 12 V rail and 3.3 V buck, under PS1's DC pins
    "C3": (11.0, 77.0, 0), "C4": (21.5, 74.0, 90), "F3": (25.0, 74.0, 90),
    "R12": (29.0, 73.5, 90), "R13": (29.0, 77.0, 90), "C5": (31.5, 77.0, 90),
    "TP1": (21.5, 78.5, 0), "TP3": (25.0, 78.5, 0),
    "D5": (14.0, 86.0, 0), "D6": (14.0, 90.5, 0),
    "C6": (20.0, 86.0, 90), "C7": (22.5, 86.0, 90), "U2": (26.0, 87.0, 0), "C8": (26.0, 84.0, 0),
    "L1": (31.0, 87.0, 0), "C9": (29.0, 91.0, 0), "C10": (32.5, 91.0, 0), "TP2": (35.0, 86.5, 0),
    # ---- ESP32-C3, antenna at the top edge
    "U1": (107.5, 13.15, 0),
    "C11": (96.0, 9.5, 90), "C12": (96.0, 13.0, 90),
    "R14": (96.0, 17.0, 90), "C13": (96.0, 20.0, 90),
    "SW2": (98.5, 27.0, 0), "SW1": (108.0, 27.0, 0),
    "R15": (104.0, 32.5, 0), "R16": (104.0, 35.0, 0), "R17": (98.0, 32.5, 0), "R18": (98.0, 35.0, 0),
    "D7": (98.0, 37.5, 0), "TP4": (104.0, 38.0, 0),
    # ---- USB-C on the right edge
    "J7": (120.0, 33.0, 90), "U7": (112.0, 34.0, 0), "R19": (112.0, 38.0, 0), "R20": (112.0, 31.0, 0),
    # ---- 433 MHz receiver, bottom-right, far from the relays and the buck
    "J8": (115.0, 66.0, 0), "FB1": (110.0, 66.0, 0), "C14": (110.0, 69.0, 0), "C15": (110.0, 71.5, 0),
    # ---- low-voltage terminals on the bottom edge, inputs above them
    "J4": (40.0, 89.5, 0),      # WALL
    "J5": (55.0, 89.5, 0),      # PHOTOCELL
    "J6": (73.0, 89.5, 0),      # AUX
    "Q3": (88.0, 76.0, 0), "R29": (88.0, 79.5, 0), "R30": (92.0, 79.5, 90), "Q4": (92.0, 76.0, 0),
    # ---- mounting holes (use printed pegs or nylon screws)
    "H1": (4.0, 4.0, 0), "H2": (4.0, 91.0, 0), "H3": (120.0, 91.0, 0), "H4": (120.0, 48.0, 0),
}

# The four input channels: (opto, 2k2, 10k pull-up, reverse diode, TVS) at x = cx.
for cx, (u, ra, rpu, d, tvs) in zip((40.0, 52.0, 64.0, 76.0), (
        ("U3", "R21", "R22", "D8", "D9"), ("U4", "R23", "R24", "D10", "D11"),
        ("U5", "R25", "R26", "D12", "D13"), ("U6", "R27", "R28", "D14", "D15"))):
    PLACE[ra] = (cx - 2.5, 71.5, 0)
    PLACE[rpu] = (cx + 3.0, 71.5, 0)
    PLACE[u] = (cx, 75.5, 0)
    PLACE[d] = (cx, 79.5, 0)
    PLACE[tvs] = (cx, 83.0, 0)

# 3D models the KiCad library doesn't have: simple boxes in door_controller.3dshapes/.
MODEL_OVERRIDE = {
    "Converter_ACDC_MeanWell_IRM-05-xx_THT": "${KIPRJMOD}/door_controller.3dshapes/IRM-05-xx.wrl",
    "USB_C_Receptacle_HRO_TYPE-C-31-M-12": "${KIPRJMOD}/door_controller.3dshapes/USB_C_HRO_TYPE-C-31-M-12.wrl",
}


def mm(v):
    return pcbnew.FromMM(v)


def pt(x, y):
    return pcbnew.VECTOR2I(mm(ORIGIN[0] + x), mm(ORIGIN[1] + y))


def load_netlist(path):
    top = parse(open(path).read())[0]
    comps = {}
    for c in find(get(top, "components"), "comp"):
        ref = get(c, "ref")[1]
        if ref.startswith("#"):
            continue
        sp = get(c, "sheetpath")
        tstamps = get(c, "tstamps")
        comps[ref] = {
            "value": get(c, "value")[1],
            "footprint": get(c, "footprint")[1],
            "path": get(sp, "tstamps")[1] + tstamps[1],
            "fields": {get(p, "name")[1]: get(p, "value")[1] for p in find(c, "property")
                       if get(p, "value") and get(p, "name")[1] in ("MPN", "Manufacturer", "LCSC")},
        }
    nets = {}
    for n in find(get(top, "nets"), "net"):
        name = get(n, "name")[1]
        for node in find(n, "node"):
            nets[(get(node, "ref")[1], get(node, "pin")[1])] = name
    return comps, nets


def fp_lib_dir(lib):
    if lib == "door_controller":
        return os.path.join(HW, "door_controller.pretty")
    return os.path.join(FP_DIR, lib + ".pretty")


def edge_line(board, a, b, layer=pcbnew.Edge_Cuts, width=0.1):
    s = pcbnew.PCB_SHAPE(board)
    s.SetShape(pcbnew.SHAPE_T_SEGMENT)
    s.SetStart(pt(*a))
    s.SetEnd(pt(*b))
    s.SetLayer(layer)
    s.SetWidth(mm(width))
    board.Add(s)


def edge_arc(board, center, start, angle):
    s = pcbnew.PCB_SHAPE(board)
    s.SetShape(pcbnew.SHAPE_T_ARC)
    s.SetCenter(pt(*center))
    s.SetStart(pt(*start))
    s.SetArcAngleAndEnd(pcbnew.EDA_ANGLE(angle, pcbnew.DEGREES_T), True)
    s.SetLayer(pcbnew.Edge_Cuts)
    s.SetWidth(mm(0.1))
    board.Add(s)


def outline(board):
    r = CORNER_R
    edge_line(board, (r, 0), (W - r, 0))
    edge_line(board, (W, r), (W, H - r))
    edge_line(board, (W - r, H), (r, H))
    edge_line(board, (0, H - r), (0, r))
    edge_arc(board, (W - r, r), (W - r, 0), 90)
    edge_arc(board, (W - r, H - r), (W, H - r), 90)
    edge_arc(board, (r, H - r), (r, H), 90)
    edge_arc(board, (r, r), (0, r), 90)


def slot(board, x0, y0, x1, y1):
    """A milled slot with round ends, as a closed Edge.Cuts outline."""
    r = (y1 - y0) / 2
    yc = (y0 + y1) / 2
    edge_line(board, (x0 + r, y0), (x1 - r, y0))
    edge_line(board, (x1 - r, y1), (x0 + r, y1))
    edge_arc(board, (x1 - r, yc), (x1 - r, y0), 180)
    edge_arc(board, (x0 + r, yc), (x0 + r, y1), 180)


def keepout(board, name, pts, pads_ok=True):
    z = pcbnew.ZONE(board)
    z.SetIsRuleArea(True)
    z.SetZoneName(name)
    z.SetDoNotAllowTracks(True)
    z.SetDoNotAllowVias(True)
    if hasattr(z, "SetDoNotAllowZoneFills"):
        z.SetDoNotAllowZoneFills(True)
    else:
        z.SetDoNotAllowCopperPour(True)
    z.SetDoNotAllowPads(not pads_ok)
    z.SetDoNotAllowFootprints(False)
    ls = pcbnew.LSET()
    ls.AddLayer(pcbnew.F_Cu)
    ls.AddLayer(pcbnew.B_Cu)
    z.SetLayerSet(ls)
    o = z.Outline()
    o.NewOutline()
    for x, y in pts:
        o.Append(mm(ORIGIN[0] + x), mm(ORIGIN[1] + y))
    board.Add(z)


def text(board, s, x, y, size=1.5, layer=pcbnew.F_SilkS):
    t = pcbnew.PCB_TEXT(board)
    t.SetText(s)
    t.SetPosition(pt(x, y))
    t.SetLayer(layer)
    t.SetTextSize(pcbnew.VECTOR2I(mm(size), mm(size)))
    t.SetTextThickness(mm(size * 0.15))
    board.Add(t)


def main():
    netlist = sys.argv[1] if len(sys.argv) > 1 else "/tmp/door.net"
    out = os.path.join(HW, "door-controller.kicad_pcb")
    comps, pin_nets = load_netlist(netlist)

    missing = set(comps) - set(PLACE)
    extra = set(PLACE) - set(comps)
    if missing or extra:
        raise SystemExit(f"not placed: {sorted(missing)}  unknown: {sorted(extra)}")

    board = pcbnew.BOARD()
    board.SetCopperLayerCount(2)
    board.GetDesignSettings().m_MinThroughDrill = mm(0.2)  # the ESP32 module's thermal vias
    netinfo = {}
    for name in sorted(set(pin_nets.values())):
        n = pcbnew.NETINFO_ITEM(board, name)
        board.Add(n)
        netinfo[name] = n

    for ref, c in sorted(comps.items()):
        lib, name = c["footprint"].split(":")
        fp = pcbnew.FootprintLoad(fp_lib_dir(lib), name)
        if fp is None:
            raise SystemExit(f"{ref}: footprint {c['footprint']} not found")
        fp.SetFPID(pcbnew.LIB_ID(lib, name))
        fp.SetReference(ref)
        fp.SetValue(c["value"])
        fp.SetPath(pcbnew.KIID_PATH(c["path"]))
        for k, v in c["fields"].items():
            if v:
                fp.SetField(k, v)
                f = fp.GetField(k)
                f.SetVisible(False)
                f.SetLayer(pcbnew.F_Fab)
        if name in MODEL_OVERRIDE:
            models = fp.Models()
            models.clear()
            m = pcbnew.FP_3DMODEL()
            m.m_Filename = MODEL_OVERRIDE[name]
            models.push_back(m)
        x, y, rot = PLACE[ref]
        board.Add(fp)
        fp.SetPosition(pt(x, y))
        fp.SetOrientationDegrees(rot)
        for pad in fp.Pads():
            net = pin_nets.get((ref, pad.GetNumber()))
            if net:
                pad.SetNet(netinfo[net])

    outline(board)
    for s in SLOTS:
        slot(board, *s)
    # isolation band between mains and low voltage: no tracks, vias or pours
    (y0, y1), (x0, x1) = BAND_Y, BAND_X
    keepout(board, "isolation", [(0, y0), (x0, y0), (x0, 0), (x1, 0), (x1, y1), (0, y1)])
    # ESP32 antenna: nothing under it, on either layer
    keepout(board, "antenna", [(93.0, 0), (122.0, 0), (122.0, 6.6), (93.0, 6.6)], pads_ok=False)

    text(board, "MAINS 230V - DANGER", 67.0, 16.6, 1.5)
    text(board, "LOW VOLTAGE", 66.0, 66.5, 1.2)
    text(board, "door-controller rev A (draft)", 104.0, 86.0, 1.0)

    board.Save(out)
    print(f"wrote {out}: {len(comps)} footprints, {len(netinfo)} nets")


if __name__ == "__main__":
    main()
