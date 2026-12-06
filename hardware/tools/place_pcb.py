#!/usr/bin/env python3
"""First placement of the door controller PCB (no tracks yet).

Runs in KiCad's Python (pcbnew). Reads the netlist exported from the
schematic, places every footprint at its position in LAYOUTS below, assigns
the pads' nets, draws the board outline, the isolation slots and keep-out
areas.

There are two candidate layouts (LAYOUTS below): "wide" writes
door-controller.kicad_pcb, "compact" writes door-controller-compact.kicad_pcb
(plus copies of the project's net classes and rules under that name).

A bootstrap tool like gen_schematic.py: once a board is edited in KiCad,
the .kicad_pcb is the source; don't run this again over hand edits.
hardware/tools/render.sh runs it in the kicad/kicad Docker image.

    python3 place_pcb.py NETLIST [wide|compact ...]

Coordinates are millimetres from the board's top-left corner, y down.
Rotation is in degrees, counter-clockwise as seen from the top.
"""
import json
import os
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gen_schematic import find, get, parse  # noqa: E402

import pcbnew  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
HW = os.path.dirname(HERE)
FP_DIR = os.environ.get("KICAD_FOOTPRINTS", "/usr/share/kicad/footprints")

ORIGIN = (50.0, 50.0)   # where the board's top-left corner sits on the page
CORNER_R = 3.0


def input_channels(xs, rows):
    """The four input channels: (opto, 2k2, 10k pull-up, reverse diode, TVS) at each x."""
    out = {}
    refs = (("U3", "R21", "R22", "D8", "D9"), ("U4", "R23", "R24", "D10", "D11"),
            ("U5", "R25", "R26", "D12", "D13"), ("U6", "R27", "R28", "D14", "D15"))
    y_r, y_u, y_d, y_tvs = rows
    for cx, (u, ra, rpu, d, tvs) in zip(xs, refs):
        out[ra] = (cx - 2.5, y_r, 0)
        out[rpu] = (cx + 2.5, y_r, 0)
        out[u] = (cx, y_u, 0)
        out[d] = (cx, y_d, 0)
        out[tvs] = (cx, y_tvs, 0)
    return out


# Rotation conventions (checked against the pads):
#   PS1 0: AC pins left, DC right; 270: AC pins up, DC down.
#   K1/K2 90: contacts up, coil down; 180: contacts left, coil right.
#   T1 0: mains loop pads up; 90: loop pads left.
#   Terminal blocks: wire entry at the bottom (0), top (180) or left edge (270).
#   J7 90: USB opening to the right edge.
LAYOUTS = {}

# ---------------------------------------------------------------- wide (A)
# Mains in a strip along the top-left (y < 40 for x < 90), ESP32 top-right.
LAYOUTS["wide"] = dict(
    file="door-controller.kicad_pcb",
    size=(124.0, 95.0),
    slots=[(4.0, 39.0, 27.0, 41.0), (31.0, 39.0, 47.0, 41.0), (53.0, 39.0, 80.0, 41.0)],
    isolation=[(0, 36.5), (86.5, 36.5), (86.5, 0), (93.5, 0), (93.5, 43.5), (0, 43.5)],
    antenna=[(93.0, 0), (122.0, 0), (122.0, 6.6), (93.0, 6.6)],
    texts=[("MAINS 230V - DANGER", 67.0, 16.6, 1.5), ("LOW VOLTAGE", 66.0, 66.5, 1.2),
           ("door-controller rev A (draft)", 104.0, 86.0, 1.0)],
    place={
        "J1": (22.16, 7.0, 180), "RV1": (30.0, 4.5, 0), "F1": (9.0, 18.0, 0), "R1": (38.0, 13.5, 270),
        "PS1": (17.0, 28.0, 270), "T1": (33.0, 46.0, 0),
        "J3": (65.24, 7.0, 180), "J2": (83.16, 7.0, 180), "K1": (62.0, 48.0, 90), "K2": (79.0, 48.0, 90),
        "D1": (58.25, 52.5, 180), "Q1": (55.0, 56.5, 0), "R6": (51.0, 55.5, 90), "R7": (51.0, 59.0, 90),
        "R8": (60.5, 56.0, 90), "D2": (60.5, 59.5, 90),
        "D3": (75.25, 52.5, 180), "Q2": (72.0, 56.5, 0), "R9": (68.0, 55.5, 90), "R10": (68.0, 59.0, 90),
        "R11": (77.5, 56.0, 90), "D4": (77.5, 59.5, 90),
        "R2": (38.9, 56.5, 0), "R3": (34.0, 59.5, 0), "R4": (34.0, 62.0, 0), "C1": (38.5, 61.0, 90),
        "R5": (43.0, 59.5, 0), "C2": (43.0, 62.0, 0),
        "C3": (11.0, 77.0, 0), "C4": (21.5, 74.0, 90), "F3": (25.0, 74.0, 90),
        "R12": (29.0, 73.5, 90), "R13": (29.0, 77.0, 90), "C5": (31.5, 77.0, 90),
        "TP1": (21.5, 78.5, 0), "TP3": (25.0, 78.5, 0),
        "D5": (14.0, 86.0, 0), "D6": (14.0, 90.5, 0),
        "C6": (20.0, 86.0, 90), "C7": (22.5, 86.0, 90), "U2": (26.0, 87.0, 0), "C8": (26.0, 84.0, 0),
        "L1": (31.0, 87.0, 0), "C9": (29.0, 91.0, 0), "C10": (32.5, 91.0, 0), "TP2": (35.0, 86.5, 0),
        "U1": (107.5, 13.15, 0),
        "C11": (96.0, 9.5, 90), "C12": (96.0, 13.0, 90), "R14": (96.0, 17.0, 90), "C13": (96.0, 20.0, 90),
        "SW2": (98.5, 27.0, 0), "SW1": (108.0, 27.0, 0),
        "R15": (104.0, 32.5, 0), "R16": (104.0, 35.0, 0), "R17": (98.0, 32.5, 0), "R18": (98.0, 35.0, 0),
        "D7": (98.0, 37.5, 0), "TP4": (104.0, 38.0, 0),
        "J7": (120.0, 33.0, 90), "U7": (112.0, 34.0, 0), "R19": (112.0, 38.0, 0), "R20": (112.0, 31.0, 0),
        "J8": (115.0, 66.0, 0), "FB1": (110.0, 66.0, 0), "C14": (110.0, 69.0, 0), "C15": (110.0, 71.5, 0),
        "J4": (40.0, 89.5, 0), "J5": (55.0, 89.5, 0), "J6": (73.0, 89.5, 0),
        "Q3": (88.0, 76.0, 0), "R29": (88.0, 79.5, 0), "R30": (92.0, 79.5, 90), "Q4": (92.0, 76.0, 0),
        "H1": (4.0, 4.0, 0), "H2": (4.0, 91.0, 0), "H3": (120.0, 91.0, 0), "H4": (120.0, 48.0, 0),
        **input_channels((40.0, 52.0, 64.0, 76.0), (71.5, 75.5, 79.5, 83.0)),
    },
)

# ------------------------------------------------------------- compact (B)
# Mains in a column down the left edge (x < 34). PS1, T1, K1 and K2 stand in a
# column across the boundary at x = 34-39.5, AC side left; everything right of
# it is low voltage, with the ESP32 top-right and the terminals on the bottom.
LAYOUTS["compact"] = dict(
    file="door-controller-compact.kicad_pcb",
    size=(100.0, 80.0),
    slots=[(35.0, 2.0, 37.0, 25.0), (35.0, 28.5, 37.0, 44.0), (35.0, 47.5, 37.0, 59.5), (35.0, 64.5, 37.0, 76.5)],
    isolation=[(34.0, 0), (39.5, 0), (39.5, 80.0), (34.0, 80.0)],
    antenna=[(70.5, 0), (99.5, 0), (99.5, 6.6), (70.5, 6.6)],
    texts=[("MAINS", 24.0, 44.6, 1.2), ("LOW VOLTAGE", 74.0, 69.0, 1.2),
           ("door-controller rev A (draft)", 60.0, 40.0, 1.2, "back")],
    place={
        # mains column: terminals on the left edge, wire entries facing out
        "H1": (4.0, 3.5, 0), "H2": (5.0, 31.5, 0),
        "J1": (5.6, 10.5, 270),   # L, N, N (motor)
        "J3": (5.6, 42.5, 270),   # L, RET, UP, DN
        "J2": (5.6, 65.0, 270),   # UP, -, DN
        "F1": (16.5, 2.5, 270), "R1": (17.5, 29.6, 0), "RV1": (23.5, 37.8, 180),
        # the boundary column
        "PS1": (26.0, 12.0, 0), "T1": (42.5, 42.0, 90), "K1": (41.6, 49.6, 180), "K2": (41.6, 66.6, 180),
        # current transformer burden, bias and filter
        "R2": (52.0, 31.0, 90), "C1": (55.0, 31.0, 90), "R3": (52.0, 35.5, 90), "R4": (55.0, 35.5, 90),
        "R5": (52.0, 40.0, 90), "C2": (55.0, 40.0, 90),
        # relay drivers, right of each coil
        "D1": (46.0, 53.35, 270), "R8": (49.0, 49.5, 90), "D2": (49.0, 53.0, 90), "Q1": (49.5, 57.5, 0),
        "R6": (53.0, 56.0, 90), "R7": (53.0, 59.5, 90),
        "D3": (46.0, 70.35, 270), "R11": (49.0, 66.5, 90), "D4": (49.0, 70.0, 90), "Q2": (49.5, 74.5, 0),
        "R9": (53.0, 73.0, 90), "R10": (53.0, 76.5, 90),
        # ESP32, antenna at the top edge; buttons and USB under it
        "U1": (85.0, 13.15, 0),
        "C11": (72.5, 8.5, 90), "C12": (72.5, 12.0, 90), "R14": (72.5, 15.0, 90), "C13": (72.5, 18.0, 90),
        "SW2": (76.5, 24.5, 0), "SW1": (85.5, 24.5, 0),
        "R17": (71.5, 30.0, 0), "R18": (75.0, 30.0, 0), "D7": (78.5, 30.0, 0), "R15": (82.0, 30.0, 0),
        "R16": (85.5, 30.0, 0), "TP4": (88.5, 30.5, 0),
        "J7": (96.0, 31.0, 90), "U7": (88.0, 35.0, 0), "R19": (83.5, 33.5, 0), "R20": (83.5, 36.0, 0),
        # 12 V rail and 3.3 V buck, below PS1's DC pins
        "C3": (60.5, 33.5, 0), "C4": (64.0, 41.0, 90), "F3": (67.0, 41.5, 90),
        "R12": (64.0, 44.5, 90), "R13": (64.0, 48.0, 90), "C5": (67.0, 47.0, 90),
        "TP1": (70.0, 46.5, 0), "TP3": (70.0, 49.5, 0),
        "D5": (73.0, 38.0, 0), "D6": (73.0, 42.0, 0), "C6": (78.5, 39.0, 90), "C7": (80.5, 39.0, 90),
        "U2": (83.5, 39.5, 0), "C8": (83.5, 43.0, 0), "L1": (79.5, 44.5, 0),
        "C9": (77.0, 48.5, 0), "C10": (81.0, 48.5, 0), "TP2": (85.0, 48.0, 0),
        # 433 MHz receiver on the right edge
        "J8": (88.0, 41.0, 90), "FB1": (87.5, 45.0, 0), "C14": (91.0, 45.0, 0), "C15": (88.0, 47.5, 0),
        # inputs above their terminals on the bottom edge, photocell switch on the right
        "J4": (56.5, 74.5, 0), "J5": (68.5, 74.5, 0), "J6": (83.5, 74.5, 0),
        "Q3": (97.0, 56.0, 0), "R29": (97.0, 59.5, 0), "R30": (97.0, 62.0, 0), "Q4": (97.0, 65.5, 0),
        "H3": (96.5, 76.5, 0), "H4": (96.5, 49.0, 0),
        **input_channels((58.5, 68.5, 78.5, 88.5), (52.5, 56.5, 61.0, 65.0)),
    },
)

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


def outline(board, W, H):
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
    if x1 - x0 >= y1 - y0:  # horizontal
        r = (y1 - y0) / 2
        yc = (y0 + y1) / 2
        edge_line(board, (x0 + r, y0), (x1 - r, y0))
        edge_line(board, (x1 - r, y1), (x0 + r, y1))
        edge_arc(board, (x1 - r, yc), (x1 - r, y0), 180)
        edge_arc(board, (x0 + r, yc), (x0 + r, y1), 180)
    else:  # vertical
        r = (x1 - x0) / 2
        xc = (x0 + x1) / 2
        edge_line(board, (x0, y0 + r), (x0, y1 - r))
        edge_line(board, (x1, y1 - r), (x1, y0 + r))
        edge_arc(board, (xc, y0 + r), (x1, y0 + r), 180)
        edge_arc(board, (xc, y1 - r), (x0, y1 - r), 180)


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


def text(board, s, x, y, size=1.5, side="front"):
    t = pcbnew.PCB_TEXT(board)
    t.SetText(s)
    t.SetPosition(pt(x, y))
    t.SetLayer(pcbnew.B_SilkS if side == "back" else pcbnew.F_SilkS)
    if side == "back":
        t.SetMirrored(True)
    t.SetTextSize(pcbnew.VECTOR2I(mm(size), mm(size)))
    t.SetTextThickness(mm(size * 0.15))
    board.Add(t)


def project_files(out):
    """A board other than door-controller.kicad_pcb gets its own copy of the project's
    net classes and design rules, so DRC treats it the same."""
    base = os.path.splitext(out)[0]
    if os.path.basename(base) == "door-controller":
        return
    with open(os.path.join(HW, "door-controller.kicad_pro")) as f:
        pro = json.load(f)
    pro["meta"]["filename"] = os.path.basename(base) + ".kicad_pro"
    with open(base + ".kicad_pro", "w") as f:
        json.dump(pro, f, indent=2)
    shutil.copyfile(os.path.join(HW, "door-controller.kicad_dru"), base + ".kicad_dru")


def build(layout, comps, pin_nets):
    L = LAYOUTS[layout]
    W, H = L["size"]
    place = L["place"]
    out = os.path.join(HW, L["file"])
    missing = set(comps) - set(place)
    extra = set(place) - set(comps)
    if missing or extra:
        raise SystemExit(f"{layout}: not placed: {sorted(missing)}  unknown: {sorted(extra)}")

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
        x, y, rot = place[ref]
        board.Add(fp)
        fp.SetPosition(pt(x, y))
        fp.SetOrientationDegrees(rot)
        for pad in fp.Pads():
            net = pin_nets.get((ref, pad.GetNumber()))
            if net:
                pad.SetNet(netinfo[net])

    outline(board, W, H)
    for s in L["slots"]:
        slot(board, *s)
    # isolation band between mains and low voltage: no tracks, vias or pours
    keepout(board, "isolation", L["isolation"])
    # ESP32 antenna: nothing under it, on either layer
    keepout(board, "antenna", L["antenna"], pads_ok=False)
    for t in L["texts"]:
        text(board, *t)

    board.Save(out)
    project_files(out)
    print(f"{layout}: wrote {out}, {W:g} x {H:g} mm, {len(comps)} footprints, {len(netinfo)} nets")


def main():
    netlist = sys.argv[1] if len(sys.argv) > 1 else "/tmp/door.net"
    layouts = sys.argv[2:] or list(LAYOUTS)
    comps, pin_nets = load_netlist(netlist)
    for layout in layouts:
        build(layout, comps, pin_nets)


if __name__ == "__main__":
    main()
