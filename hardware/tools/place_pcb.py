#!/usr/bin/env python3
"""Placement of the door controller PCB (no tracks).

Runs in KiCad's Python (pcbnew). Reads the netlist exported from the
schematic, places every footprint at its position in LAYOUT below, assigns
the pads' nets, draws the board outline, the isolation slots and keep-out
areas, and writes door-controller.kicad_pcb. route_pcb.py adds the tracks.

A bootstrap tool like gen_schematic.py: once the board is edited in KiCad,
the .kicad_pcb is the source; don't run this again over hand edits.
hardware/tools/route.sh runs it in the kicad/kicad Docker image.

    python3 place_pcb.py NETLIST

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
#
# Mains in a column down the left edge (x < 34). PS1, T1, K1 and K2 stand in a
# column across the boundary at x = 34-39.5, AC side left; everything right of
# it is low voltage, with the ESP32 top-right and the terminals on the bottom.
LAYOUT = dict(
    file="door-controller.kicad_pcb",
    size=(100.0, 80.0),
    slots=[(35.0, 2.0, 37.0, 25.0), (35.0, 28.5, 37.0, 44.0), (35.0, 47.5, 37.0, 59.5), (35.0, 64.5, 37.0, 76.5)],
    isolation=[(34.0, 0), (39.5, 0), (39.5, 80.0), (34.0, 80.0)],
    antenna=[(70.5, 0), (99.5, 0), (99.5, 6.6), (70.5, 6.6)],
    texts=[("MAINS", 17.0, 41.2, 1.2), ("door-controller rev A (draft)", 60.0, 40.0, 1.2, "back"),
           # terminal names and pin labels; a name that starts with a reference replaces it
           ("J1 MAINS IN", 5.6, 6.4, 0.8), ("L", 12.6, 10.5, 1.0), ("N", 12.6, 15.58, 1.0), ("N", 12.6, 20.66, 1.0),
           ("J3 OVERRIDE", 5.6, 38.9, 0.8), ("L", 12.9, 42.5, 1.0), ("RET", 12.9, 47.58, 1.0),
           ("UP", 12.9, 52.66, 1.0), ("DN", 12.9, 57.74, 1.0),
           ("J2 MOTOR", 5.6, 61.4, 0.8), ("UP", 12.9, 65.0, 1.0), ("DN", 12.9, 75.16, 1.0),
           ("J4 WALL", 60.0, 67.6, 0.8), ("OPEN", 56.5, 69.9, 0.8), ("CLS", 60.0, 69.9, 0.8), ("GND", 63.5, 69.9, 0.8),
           ("J5 PHOTOCELL", 73.75, 67.6, 0.8), ("+12V", 68.5, 69.9, 0.8), ("TX+", 72.0, 69.9, 0.8),
           ("GND", 75.5, 69.9, 0.8), ("BEAM", 79.0, 69.9, 0.8),
           ("J6 AUX", 87.0, 67.6, 0.8), ("IN", 83.5, 69.9, 0.8), ("GND", 87.0, 69.9, 0.8), ("+12V", 90.5, 69.9, 0.8)],
    place={
        # mains column: terminals on the left edge, wire entries facing out
        "H1": (4.0, 3.5, 0), "H2": (5.0, 31.5, 0),
        "J1": (5.6, 10.5, 270),   # L, N, N (motor)
        "J3": (5.6, 42.5, 270),   # L, RET, UP, DN
        "J2": (5.6, 65.0, 270),   # UP, -, DN
        # F1: BLX-A-B holder, pins 22.3 mm apart, body 3.1 mm past each pin.
        # R1 is turned round (its pins' nets swapped in the schematic) so its upright body
        # stands at x = 25 mm, clear of the fuse holder.
        "F1": (16.6, 3.3, 270), "R1": (25.12, 30.5, 180), "RV1": (23.5, 37.8, 180),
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
        # buck: input caps under U2's VIN and GND pins, L1 right of its SW pin,
        # output caps under L1 (route_pcb.py draws these tracks by hand)
        "D5": (73.5, 39.3, 180), "D6": (73.5, 43.0, 180),
        "U2": (80.0, 40.3, 0), "C7": (80.0, 42.8, 0), "C6": (80.0, 44.7, 0), "C8": (81.4, 37.7, 0),
        "R31": (76.6, 36.0, 90), "R32": (78.2, 36.0, 90),   # feedback divider, above U2's FB pin
        "L1": (85.3, 40.3, 0), "C9": (86.8, 44.3, 270), "C10": (84.7, 44.3, 270), "TP2": (82.0, 48.0, 0),
        # photocell transmitter switch, right of the buck
        "Q3": (90.5, 39.0, 0), "Q4": (95.5, 39.0, 0), "R29": (90.5, 42.5, 0), "R30": (95.5, 42.5, 0),
        # 433 MHz receiver on the right edge, ~18 mm from the buck's inductor; module stands up
        "J8": (97.5, 54.5, 0), "FB1": (94.3, 55.0, 90), "C14": (94.3, 58.6, 90), "C15": (94.3, 62.0, 90),
        # inputs above their terminals on the bottom edge
        "J4": (56.5, 74.5, 0), "J5": (68.5, 74.5, 0), "J6": (83.5, 74.5, 0),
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


# ------------------------------------------------------------------ silkscreen
SILK_GAP = 0.2      # between a reference and anything else on the silkscreen or a pad


def to_mm(v):
    return (pcbnew.ToMM(v.x) - ORIGIN[0], pcbnew.ToMM(v.y) - ORIGIN[1])


def box_mm(b, grow=0.0):
    x0, y0 = to_mm(b.GetOrigin())
    x1, y1 = to_mm(b.GetEnd())
    return (min(x0, x1) - grow, min(y0, y1) - grow, max(x0, x1) + grow, max(y0, y1) + grow)


def overlaps(a, b):
    return a[0] < b[2] and b[0] < a[2] and a[1] < b[3] and b[1] < a[3]


def place_refs(board, L):
    """Move each reference designator next to its part, where it touches no
    pad, no other silkscreen and no other part's body; hide it where nothing fits."""
    W, H = L["size"]
    fps = list(board.GetFootprints())
    yard, body = {}, {}
    for fp in fps:
        r = fp.GetReference()
        c = fp.GetCourtyard(pcbnew.F_CrtYd)
        yard[r] = box_mm(c.BBox() if c.OutlineCount() else fp.GetBoundingBox(False))
        fab = [box_mm(g.GetBoundingBox()) for g in fp.GraphicalItems()
               if g.GetClass() == "PCB_SHAPE" and g.GetLayer() == pcbnew.F_Fab]
        body[r] = ((min(b[0] for b in fab), min(b[1] for b in fab), max(b[2] for b in fab), max(b[3] for b in fab))
                   if fab else yard[r])
    pads = [(fp.GetReference(), box_mm(p.GetBoundingBox(), SILK_GAP)) for fp in fps for p in fp.Pads()]
    lines = [(fp.GetReference(), box_mm(g.GetBoundingBox(), SILK_GAP)) for fp in fps
             for g in fp.GraphicalItems()
             if g.GetClass() in ("PCB_SHAPE", "PCB_TEXT") and g.GetLayer() == pcbnew.F_SilkS]
    fixed = [box_mm(d.GetBoundingBox(), SILK_GAP) for d in board.GetDrawings()
             if d.GetClass() == "PCB_TEXT" and d.GetLayer() == pcbnew.F_SilkS]
    fixed += [(x0 - 0.3, y0 - 0.3, x1 + 0.3, y1 + 0.3) for x0, y0, x1, y1 in L["slots"]]
    area = lambda r: (yard[r][2] - yard[r][0]) * (yard[r][3] - yard[r][1])  # noqa: E731
    titled = {t[0].split()[0] for t in L["texts"]}
    placed = []
    hidden = []
    for fp in sorted(fps, key=lambda f: -area(f.GetReference())):
        ref = fp.GetReference()
        f = fp.Reference()
        if ref.startswith("H") or ref in titled:
            f.SetVisible(False)
            continue
        f.SetHorizJustify(pcbnew.GR_TEXT_H_ALIGN_CENTER)
        f.SetVertJustify(pcbnew.GR_TEXT_V_ALIGN_CENTER)
        x0, y0, x1, y1 = yard[ref]
        cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
        done = False
        for size in (1.0, 0.8):
            f.SetTextSize(pcbnew.VECTOR2I(mm(size), mm(size)))
            f.SetTextThickness(mm(size * 0.15))
            tw = len(ref) * size * 0.9
            g = SILK_GAP + 0.1
            cands = []
            for e in (0.0, 0.6):   # right at the courtyard, then a little further out
                cands += [(cx, y0 - g - e - size / 2, 0), (cx, y1 + g + e + size / 2, 0),
                          (x1 + g + e + tw / 2, cy, 0), (x0 - g - e - tw / 2, cy, 0),
                          (x1 + g + e + size / 2, cy, 90), (x0 - g - e - size / 2, cy, 90),
                          (x0 + tw / 2, y0 - g - e - size / 2, 0), (x1 - tw / 2, y0 - g - e - size / 2, 0),
                          (x0 + tw / 2, y1 + g + e + size / 2, 0), (x1 - tw / 2, y1 + g + e + size / 2, 0)]
            if area(ref) > 150:   # big parts: the reference goes inside the outline first
                cands.insert(0, (cx, cy, 0))
            for x, y, rot in cands:
                f.SetTextAngleDegrees(rot)
                f.SetPosition(pt(x, y))
                bb = box_mm(f.GetBoundingBox())
                if bb[0] < 0.5 or bb[1] < 0.5 or bb[2] > W - 0.5 or bb[3] > H - 0.5:
                    continue
                if any(overlaps(bb, b) for _, b in pads + lines):
                    continue
                if any(overlaps(bb, b) for b in fixed + placed):
                    continue
                if any(overlaps(bb, body[r]) for r in body if r != ref and not r.startswith("H")):
                    continue
                placed.append((bb[0] - SILK_GAP, bb[1] - SILK_GAP, bb[2] + SILK_GAP, bb[3] + SILK_GAP))
                done = True
                break
            if done:
                break
        if not done:
            f.SetVisible(False)
            hidden.append(ref)
    return hidden


def build(comps, pin_nets):
    L = LAYOUT
    W, H = L["size"]
    place = L["place"]
    out = os.path.join(HW, L["file"])
    missing = set(comps) - set(place)
    extra = set(place) - set(comps)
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
    hidden = place_refs(board, L)

    board.Save(out)
    print(f"wrote {out}, {W:g} x {H:g} mm, {len(comps)} footprints, {len(netinfo)} nets")
    if hidden:
        print(f"no room on the silkscreen for: {' '.join(sorted(hidden))} (hidden; still on F.Fab)")


def main():
    netlist = sys.argv[1] if len(sys.argv) > 1 else "/tmp/door.net"
    comps, pin_nets = load_netlist(netlist)
    build(comps, pin_nets)


if __name__ == "__main__":
    main()
