#!/usr/bin/env python3
"""Routing of the door controller PCB, around the Freerouting autorouter.

Runs in KiCad's Python (pcbnew), in two steps around the autorouter:

    python3 route_pcb.py prepare BOARD DSN   hand-drawn tracks, fence, export for Freerouting
    java -jar freerouting.jar -de DSN -do SES -mt 1 ...
    python3 route_pcb.py finish BOARD SES    import, cleanup, ground pours and stitching

Two groups of tracks are drawn here, locked, rather than autorouted:
- MAINS: paths worked out against the pads' real sizes so that every mains
  net keeps 2.5 mm from the others; where two cross, one is on the bottom.
- BUCK: the 3.3 V converter's input, switch and output loops, kept short.

For the autorouter, a temporary rule area ("autoroute fence") covers the mains
side, so no low-voltage track comes within 6.5 mm of mains copper. Freerouting
doesn't know the custom rules in door-controller.kicad_dru; the fence does
their job while it routes, and DRC checks the result. The export is sorted
(canonical_dsn) so the same board always routes the same way.

hardware/tools/route.sh runs the whole sequence in Docker.
Coordinates are millimetres from the board's top-left corner, y down.
"""
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from place_pcb import CORNER_R, LAYOUT, ORIGIN, edge_arc, edge_line, mm, pt, slot  # noqa: E402

import pcbnew  # noqa: E402

TOP, BOT = pcbnew.F_Cu, pcbnew.B_Cu
W = 1.5    # mains track width
WL = 1.2   # in the 6.5 mm lane between the two relays' contact rows

# (net, layer, width, path); a path point is (x, y) or "REF.PAD" for a pad's
# centre. The relays' contacts have two legs each; the
# legs are joined so both carry current. Branches end on a pad centre or on a
# corner of another path: Freerouting doesn't see a branch that ends mid-segment.
MAINS = [
    # J1-1 live in -> F1
    ("AC_L_IN", TOP, W, [(5.6, 10.5), (11.6, 4.5), (15.3, 4.5), "F1.1"]),
    # neutral: J1-2 (supply) - J1-3 (motor), on to PS1 under F1's middle hole, and to RV1
    ("AC_N", TOP, W, [(5.6, 15.58), (5.6, 20.66)]),
    ("AC_N", TOP, W, [(5.6, 20.66), (6.96, 19.3), (22.0, 19.3), (26.0, 15.3), (26.0, 12.0)]),
    ("AC_N", TOP, W, [(5.6, 20.66), (9.6, 24.66), (9.6, 32.0), (12.7, 35.1), (16.0, 35.1)]),
    # fused live: F1-2 -> R1-1, RV1-1 and the CT loop's pad T1-2
    ("AC_L", TOP, W, ["F1.2", (17.5, 26.6), "R1.2", (22.0, 35.0), (29.6, 35.0), (32.0, 32.1)]),
    ("AC_L", TOP, W, [(23.5, 37.8), (23.5, 36.5), (22.0, 35.0)]),
    # R1-2 -> PS1's L pin
    ("AC_L_PSU", TOP, W, ["R1.1", (25.12, 26.0), (26.0, 25.12), (26.0, 22.75)]),
    # back from the CT loop (T1-1) to J3-1, on the bottom where it passes under AC_L_RLY
    ("AC_L_CT", BOT, W, [(32.0, 40.1), (29.6, 42.5), (5.6, 42.5)]),
    # J3-2, the override chain's return, over K1's UP contact to K1's common
    ("AC_L_RLY", TOP, W, [(5.6, 47.58), (9.0, 47.58), (11.9, 44.68), (21.3, 44.68), (21.3, 49.6),
                          (21.3, 57.1)]),
    # UP: K1 NO -> J3-3 and J2-1, the second through the lane between the relays
    ("AC_MOTOR_UP", TOP, W, [(16.26, 49.6), (16.26, 57.1)]),
    ("AC_MOTOR_UP", TOP, W, [(5.6, 52.66), (13.2, 52.66), (16.26, 49.6)]),
    ("AC_MOTOR_UP", TOP, WL, [(5.6, 65.0), (8.75, 61.85), (16.26, 61.85), (16.26, 57.1)]),
    # K1 NC -> K2 common, through the same lane
    ("AC_K1_NC", TOP, W, [(26.34, 49.6), (26.34, 57.1)]),
    ("AC_K1_NC", TOP, WL, [(26.34, 57.1), (26.34, 61.85), (21.3, 61.85), (21.3, 66.6)]),
    ("AC_K1_NC", TOP, W, [(21.3, 66.6), (21.3, 74.1)]),
    # DOWN: K2 NO -> J2-3, and to J3-4 on the bottom (crosses the UP lane)
    ("AC_MOTOR_DOWN", TOP, W, [(16.26, 66.6), (16.26, 74.1)]),
    ("AC_MOTOR_DOWN", TOP, W, [(5.6, 75.16), (15.2, 75.16), (16.26, 74.1)]),
    ("AC_MOTOR_DOWN", BOT, W, [(5.6, 57.74), (9.96, 62.1), (12.0, 62.1), (16.26, 66.36), (16.26, 66.6)]),
    # K2's unused NC contact: its two legs joined, so they aren't a loose connection
    ("unconnected-(K2-Pad12)", TOP, W, [(26.34, 66.6), (26.34, 74.1)]),
]

# The 3.3 V buck's loops, kept short and wide by hand: input caps C7/C6 under
# U2's VIN and GND pins, SW straight to L1, output caps C10/C9 under L1, and
# a ground track back under it all with two vias to the bottom pour.
WB = 0.6
BUCK = [
    ("VIN_BUCK", TOP, WB, ["D5.1", (76.0, 39.3), (77.0, 40.3), "U2.2", "U2.3", (79.225, 41.615), "C7.1", "C6.1"]),
    ("VIN_BUCK", TOP, WB, ["D6.1", (77.35, 43.0), "C6.1"]),
    ("BUCK_SW", TOP, WB, ["U2.5", (83.275, 40.3), "L1.1"]),
    ("BUCK_SW", TOP, 0.4, ["C8.2", (82.6, 38.125), (82.6, 39.625), (83.275, 40.3)]),
    ("BUCK_BST", TOP, 0.4, ["U2.6", (80.625, 38.835), "C8.1"]),
    ("+3V3", TOP, WB, ["L1.2", "C9.1", (85.75, 43.35), "C10.1"]),
    # feedback: divider R31/R32 above U2's FB pin; R31's top end senses the output caps
    # through the bottom layer
    ("BUCK_FB", TOP, 0.3, ["R31.1", "R32.1", (78.8625, 37.4375), "U2.1"]),
    ("+3V3", TOP, 0.3, ["R31.2", (76.6, 34.4)]),
    ("+3V3", BOT, 0.3, [(76.6, 34.4), (85.75, 43.35)]),
    ("GND", TOP, WB, ["U2.4", (80.775, 41.615), "C7.2", "C6.2", (81.5, 45.25), (82.6, 45.25), (83.6, 45.25),
                      "C10.2", "C9.2"]),
]
BUCK_VIAS = [("GND", 82.6, 45.25), ("GND", 83.6, 45.25), ("+3V3", 76.6, 34.4), ("+3V3", 85.75, 43.35)]
MIN_TRACK = 0.15   # the board's minimum; Freerouting necks some tracks below it at fine-pitch pads

# The mains side plus 6.5 mm: the T1 loop pads reach x = 33.7, so x < 40.3 next
# to them; below T1 the isolation band (x < 39.5) is already wider than needed.
FENCE = [(-1.0, -1.0), (40.3, -1.0), (40.3, 46.0), (39.5, 46.0), (39.5, 81.0), (-1.0, 81.0)]
FENCE_NAME = "autoroute fence"

# Ground pours: the whole low-voltage side, both layers. The board outline,
# the antenna keep-out and the 6.5 mm rule cut them back where needed.
GND_POUR = [(39.5, 0.0), (100.0, 0.0), (100.0, 80.0), (39.5, 80.0)]

# Freerouting keeps only its normal clearance from the board edge; it gets an
# outline this much smaller, so its tracks stay clear of the 0.5 mm edge rule.
EDGE_INSET = 0.5

# Stitching vias between the two ground pours, on this grid wherever both
# layers have ground with room for the via, outside every courtyard.
STITCH_PITCH = 4.0
STITCH_VIA = (0.6, 0.3)   # diameter, drill


def net_names(board):
    """Full net names by their short names ("AC_L" for "/Mains and motor/AC_L").
    Read before ImportSpecctraSES: after it, the board's net map isn't usable
    from Python, but FindNet() still is."""
    out = {}
    for name in board.GetNetsByName().keys():
        n = str(name)
        out[n] = n
        out[n.rsplit("/", 1)[-1]] = n
    return out


def net(board, names, short):
    if short not in names:
        raise SystemExit(f"no net {short}")
    return board.FindNet(names[short])


def pad_xy(board, ref_pad):
    ref, num = ref_pad.split(".")
    pads = [p for p in board.FindFootprintByReference(ref).Pads() if p.GetNumber() == num]
    if len(pads) != 1:
        raise SystemExit(f"{ref_pad}: {len(pads)} pads")
    p = pads[0].GetPosition()
    return (pcbnew.ToMM(p.x) - ORIGIN[0], pcbnew.ToMM(p.y) - ORIGIN[1])


def add_track(board, net, layer, width, a, b, locked=True):
    t = pcbnew.PCB_TRACK(board)
    t.SetStart(pt(*a))
    t.SetEnd(pt(*b))
    t.SetWidth(mm(width))
    t.SetLayer(layer)
    t.SetNet(net)
    t.SetLocked(locked)
    board.Add(t)


def add_fixed(board, names):
    """The hand-drawn tracks (MAINS, BUCK) and vias, locked: Freerouting keeps
    them, and KiCad's session import replaces only unlocked tracks."""
    for short, layer, width, path in MAINS + BUCK:
        n = net(board, names, short)
        path = [pad_xy(board, p) if isinstance(p, str) else p for p in path]
        for a, b in zip(path, path[1:]):
            add_track(board, n, layer, width, a, b)
    for short, x, y in BUCK_VIAS:
        v = pcbnew.PCB_VIA(board)
        v.SetPosition(pt(x, y))
        v.SetWidth(mm(STITCH_VIA[0]))
        v.SetDrill(mm(STITCH_VIA[1]))
        v.SetNet(net(board, names, short))
        v.SetLocked(True)
        board.Add(v)


def remove_tracks(board, nets=None):
    """All tracks and vias, or only those on the given nets (full names)."""
    for t in list(board.GetTracks()):
        if nets is None or t.GetNetname() in nets:
            board.Delete(t)


def remove_zones(board, names):
    for z in list(board.Zones()):
        if z.GetZoneName() in names:
            board.Delete(z)


def polygon(zone, pts):
    o = zone.Outline()
    o.NewOutline()
    for x, y in pts:
        o.Append(mm(ORIGIN[0] + x), mm(ORIGIN[1] + y))


def add_fence(board):
    z = pcbnew.ZONE(board)
    z.SetIsRuleArea(True)
    z.SetZoneName(FENCE_NAME)
    z.SetDoNotAllowTracks(True)
    z.SetDoNotAllowVias(True)
    z.SetDoNotAllowZoneFills(True)
    z.SetDoNotAllowPads(False)
    z.SetDoNotAllowFootprints(False)
    ls = pcbnew.LSET()
    ls.AddLayer(TOP)
    ls.AddLayer(BOT)
    z.SetLayerSet(ls)
    polygon(z, FENCE)
    board.Add(z)


def add_gnd_pours(board, names):
    gnd = net(board, names, "GND")
    for layer, name in ((TOP, "GND top"), (BOT, "GND bottom")):
        z = pcbnew.ZONE(board)
        z.SetZoneName(name)
        z.SetLayer(layer)
        z.SetNet(gnd)
        z.SetLocalClearance(mm(0.3))
        z.SetMinThickness(mm(0.25))
        z.SetPadConnection(pcbnew.ZONE_CONNECTION_THT_THERMAL)   # SMD pads solid
        z.SetThermalReliefGap(mm(0.4))
        z.SetThermalReliefSpokeWidth(mm(0.5))
        z.SetIslandRemovalMode(pcbnew.ISLAND_REMOVAL_MODE_NEVER)   # until stitched
        z.SetAssignedPriority(0)
        polygon(z, GND_POUR)
        board.Add(z)


def remove_dangling_vias(board):
    """Vias the autorouter left with tracks on only one layer (not ground: the
    pours connect those)."""
    tracks = [t for t in board.GetTracks() if t.Type() == pcbnew.PCB_TRACE_T]
    gone = 0
    for v in [t for t in board.GetTracks() if t.Type() == pcbnew.PCB_VIA_T]:
        if v.IsLocked() or v.GetNetname() == "GND":
            continue
        p, r = v.GetPosition(), v.GetWidth(TOP) // 2
        near = lambda q: (q.x - p.x) ** 2 + (q.y - p.y) ** 2 <= r * r  # noqa: E731
        layers = {t.GetLayer() for t in tracks
                  if t.GetNetCode() == v.GetNetCode() and (near(t.GetStart()) or near(t.GetEnd()))}
        if len(layers) < 2:
            board.Delete(v)
            gone += 1
    return gone


def _seg_dist2(p, a, b):
    ax, ay, bx, by = a.x, a.y, b.x, b.y
    dx, dy = bx - ax, by - ay
    L = dx * dx + dy * dy
    t = 0 if L == 0 else max(0.0, min(1.0, ((p.x - ax) * dx + (p.y - ay) * dy) / L))
    qx, qy = ax + t * dx - p.x, ay + t * dy - p.y
    return qx * qx + qy * qy


def remove_dangling_tracks(board):
    """Unlocked track ends that touch nothing of their net (left over where
    remove_dangling_vias took a via away), repeated until none are left."""
    gone = 0
    while True:
        items = list(board.GetTracks())
        pads = [p for fp in board.GetFootprints() for p in fp.Pads()]
        dead = []
        for t in items:
            if t.Type() != pcbnew.PCB_TRACE_T or t.IsLocked():
                continue
            for end in (t.GetStart(), t.GetEnd()):
                ok = any(p.GetNetCode() == t.GetNetCode() and p.HitTest(end) for p in pads)
                for o in items:
                    if ok:
                        break
                    if o is t or o.GetNetCode() != t.GetNetCode():
                        continue
                    if o.Type() == pcbnew.PCB_VIA_T:
                        r = o.GetWidth(TOP) // 2
                        ok = (o.GetPosition().x - end.x) ** 2 + (o.GetPosition().y - end.y) ** 2 <= r * r
                    elif o.GetLayer() == t.GetLayer():
                        ok = _seg_dist2(end, o.GetStart(), o.GetEnd()) <= (o.GetWidth() / 2) ** 2
                if not ok:
                    dead.append(t)
                    break
        if not dead:
            return gone
        for t in dead:
            board.Delete(t)
        gone += len(dead)


def fill(board):
    pcbnew.ZONE_FILLER(board).Fill(board.Zones())


def inset_outline(board, d):
    """Replace Edge.Cuts with the board outline shrunk by d (slots unchanged)."""
    for s in list(board.GetDrawings()):
        if s.GetLayer() == pcbnew.Edge_Cuts:
            board.Delete(s)
    w, h = LAYOUT["size"]
    r = CORNER_R
    edge_line(board, (r, d), (w - r, d))
    edge_line(board, (w - d, r), (w - d, h - r))
    edge_line(board, (w - r, h - d), (r, h - d))
    edge_line(board, (d, h - r), (d, r))
    edge_arc(board, (w - r, r), (w - r, d), 90)
    edge_arc(board, (w - r, h - r), (w - d, h - r), 90)
    edge_arc(board, (r, h - r), (r, h - d), 90)
    edge_arc(board, (r, r), (d, r), 90)
    for sl in LAYOUT["slots"]:
        slot(board, *sl)


def add_stitching(board, names):
    """Vias joining the two ground pours: one on a grid wherever both layers
    have room, then one in every pocket of ground copper (on either layer)
    that has no via or through-hole ground pad yet. Run on a fill that keeps
    islands; the final fill then drops only pockets that had no room."""
    gnd = net(board, names, "GND")
    dia, drill = STITCH_VIA
    keep = mm(dia / 2 + 0.35)
    fills = {z.GetLayer(): z.GetFilledPolysList(z.GetLayer()) for z in board.Zones()
             if not z.GetIsRuleArea() and z.GetNetname() == "GND"}
    module = board.FindFootprintByReference("U1").GetCourtyard(pcbnew.F_CrtYd)
    yards = [c for fp in board.GetFootprints() for c in (fp.GetCourtyard(pcbnew.F_CrtYd),
                                                          fp.GetCourtyard(pcbnew.B_CrtYd))
             if c.OutlineCount()]
    ring = [(1, 0), (0.7071, 0.7071), (0, 1), (-0.7071, 0.7071), (-1, 0), (-0.7071, -0.7071),
            (0, -1), (0.7071, -0.7071)]

    def probe(c):
        return [c] + [pcbnew.VECTOR2I(c.x + int(keep * dx), c.y + int(keep * dy)) for dx, dy in ring]

    def on_both(c):
        return all(f.Contains(p) for f in fills.values() for p in probe(c))

    joints = [t.GetPosition() for t in board.GetTracks() if t.Type() == pcbnew.PCB_VIA_T and t.GetNetname() == "GND"]
    tht = []   # through-hole ground pads: points just outside them, where their spokes land
    for fp in board.GetFootprints():
        for p in fp.Pads():
            if p.GetNetname() == "GND" and p.GetAttribute() == pcbnew.PAD_ATTRIB_PTH:
                bb = p.GetBoundingBox()
                m = mm(0.6)
                c = p.GetPosition()
                tht.append([c, pcbnew.VECTOR2I(bb.GetLeft() - m, c.y), pcbnew.VECTOR2I(bb.GetRight() + m, c.y),
                            pcbnew.VECTOR2I(c.x, bb.GetTop() - m), pcbnew.VECTOR2I(c.x, bb.GetBottom() + m)])
                joints.append(c)

    def via(c):
        v = pcbnew.PCB_VIA(board)
        v.SetPosition(c)
        v.SetWidth(mm(dia))
        v.SetDrill(mm(drill))
        v.SetNet(gnd)
        board.Add(v)
        joints.append(c)

    added = 0
    w, h = LAYOUT["size"]
    y = STITCH_PITCH / 2
    while y < h:
        x = GND_POUR[0][0] + STITCH_PITCH / 2
        while x < w:
            c = pt(x, y)
            if on_both(c) and not any(yd.Contains(c) for yd in yards):
                via(c)
                added += 1
            x += STITCH_PITCH
        y += STITCH_PITCH

    # Pockets: union the filled outlines of both layers through every via and
    # through-hole ground pad, then give each pocket outside the main pour a
    # via onto copper that is in it.
    near = mm(dia / 2 + 0.05)   # the fill already keeps its clearance from other nets
    lay = list(fills.items())
    parent = {}

    def find(k):
        while parent.setdefault(k, k) != k:
            k = parent[k]
        return k

    def union(a, b):
        parent[find(a)] = find(b)

    def where(c):
        return [(L, i) for L, poly in lay for i in range(poly.OutlineCount()) if poly.Contains(c, i)]

    def link(c):
        hits = where(c)
        for h in hits[1:]:
            union(hits[0], h)

    for j in joints:
        link(j)
    for pts in tht:
        hits = [h for q in pts for h in where(q)]
        for h in hits[1:]:
            union(hits[0], h)
    sizes = {(L, i): poly.Outline(i).BBox().GetArea() for L, poly in lay for i in range(poly.OutlineCount())}
    main = max(sizes, key=sizes.get)
    ring_n = lambda c: [c] + [pcbnew.VECTOR2I(c.x + int(near * dx), c.y + int(near * dy)) for dx, dy in ring]  # noqa: E731
    step = mm(0.2)
    for (L, i) in sorted(sizes, key=sizes.get):
        if find((L, i)) == find(main):
            continue
        poly = fills[L]
        box = poly.Outline(i).BBox()
        found = None
        yy = box.GetTop()
        while yy <= box.GetBottom() and not found:
            xx = box.GetLeft()
            while xx <= box.GetRight():
                c = pcbnew.VECTOR2I(xx, yy)
                pts = ring_n(c)
                if all(poly.Contains(q, i) for q in pts) and not module.Contains(c):
                    for L2, poly2 in lay:
                        if L2 == L:
                            continue
                        for k in range(poly2.OutlineCount()):
                            if find((L2, k)) == find(main) and all(poly2.Contains(q, k) for q in pts):
                                found = c
                                break
                        if found:
                            break
                if found:
                    break
                xx += step
            yy += step
        if found:
            via(found)
            link(found)
            added += 1
    return added


def hand_routed_drops(board):
    """Pins the autorouter shouldn't connect: in each group of pads that BUCK
    paths already join, all but the first. Freerouting checks hand-drawn tracks
    on fine-pitch pads against stricter clearances than KiCad, doesn't count
    them as connections, and then skips its optimiser."""
    groups = []   # (net, points, pads)
    for short, _layer, _width, path in BUCK:
        pts, pads = set(), []
        for p in path:
            x, y = pad_xy(board, p) if isinstance(p, str) else p
            pts.add((round(x, 3), round(y, 3)))
            if isinstance(p, str):
                pads.append(p.replace(".", "-"))
        for g in [g for g in groups if g[0] == short and g[1] & pts]:
            groups.remove(g)
            pts |= g[1]
            pads = g[2] + [q for q in pads if q not in g[2]]
        groups.append((short, pts, pads))
    drops = {}
    for short, _pts, pads in groups:
        drops.setdefault(short, set()).update(pads[1:])
    return drops


def drop_pins(dsn_path, names, drops):
    full = {names[short]: pins for short, pins in drops.items()}
    text = open(dsn_path).read()

    def fix(m):
        name = m.group(1).strip('"')
        if name not in full:
            return m.group(0)
        pins = [q for q in m.group(2).split() if q not in full[name]]
        return f"(net {m.group(1)}\n      (pins {' '.join(pins)})"

    text = re.sub(r'\(net ("[^"]*"|[^\s()]+)\s+\(pins ([^)]*)\)', fix, text)
    open(dsn_path, "w").write(text)


def _dsn_tree(text):
    """Lists in a Specctra file as {s, e, toks, kids} with character offsets.
    (string_quote ") is the one unbalanced quote; it's masked, same length."""
    t = text.replace('(string_quote ")', "(string_quote Q)")
    root = {"s": 0, "e": len(t), "toks": [], "kids": []}
    stack = [root]
    for m in re.finditer(r'\(|\)|"[^"]*"|[^\s()"]+', t):
        g = m.group(0)
        if g == "(":
            node = {"s": m.start(), "toks": [], "kids": []}
            stack[-1]["kids"].append(node)
            stack.append(node)
        elif g == ")":
            stack.pop()["e"] = m.end()
        else:
            stack[-1]["toks"].append(g)
    return root["kids"][0]


def canonical_dsn(dsn_path):
    """Sort the export's components, images, nets and wires, and name images by
    their contents. KiCad writes them in a different order on every run, and
    Freerouting's result depends on the order; sorted, the same board always
    routes the same way. Blocks are moved as text, not re-serialised:
    Freerouting's parser cares about some line breaks (a layer's name must be
    on the same line as "layer")."""
    text = open(dsn_path).read()
    pcb = _dsn_tree(text)
    sec = {k["toks"][0]: k for k in pcb["kids"]}
    head = lambda n: n["toks"][0] if n["toks"] else ""  # noqa: E731

    def raw(n):
        return text[n["s"]:n["e"]]

    # images: named by their contents, in sorted order
    images = [k for k in sec["library"]["kids"] if head(k) == "image"]

    def body(n):   # an image without its name
        return text[n["kids"][0]["s"]:n["e"]] if n["kids"] else ""

    rename = {}
    for i, img in enumerate(sorted(images, key=lambda n: (body(n), n["toks"][1]))):
        rename[img["toks"][1]] = f"IMG{i:03d}"

    def render(n, sort_kinds=()):
        kids = n["kids"]
        h = head(n)
        if h in ("image", "component") and len(n["toks"]) > 1:
            start = text[n["s"]:kids[0]["s"] if kids else n["e"]]
            start = start.replace(n["toks"][1], rename.get(n["toks"][1], n["toks"][1]), 1)
        else:
            start = text[n["s"]:kids[0]["s"] if kids else n["e"]]
        if h == "pins":
            return "(pins " + " ".join(sorted(n["toks"][1:])) + ")"
        if h == "class":
            start = "(class " + n["toks"][1] + " " + " ".join(sorted(n["toks"][2:])) + "\n      "
        if not kids:
            return start
        sub = {"placement": ("component",), "component": ("place",), "library": ("image", "padstack"),
               "network": ("net", "class"), "wiring": ("wire", "via"), "structure": ("keepout",)}
        parts = [render(k) for k in kids]
        for kind in sub.get(h, ()):
            idx = [i for i, k in enumerate(kids) if head(k) == kind]
            for i, part in zip(idx, sorted(parts[i] for i in idx)):
                parts[i] = part
        out = start
        for i, k in enumerate(kids):
            out += parts[i] + text[k["e"]:kids[i + 1]["s"] if i + 1 < len(kids) else n["e"]]
        return out

    out = text[:pcb["s"]] + render(pcb) + text[pcb["e"]:]
    open(dsn_path, "w").write(out)


def prepare(board_path, dsn_path):
    board = pcbnew.LoadBoard(board_path)
    remove_tracks(board)
    remove_zones(board, {FENCE_NAME, "GND top", "GND bottom"})
    add_fixed(board, net_names(board))
    add_fence(board)
    board.Save(board_path)
    inset_outline(board, EDGE_INSET)   # for the export only; the saved board keeps the real one
    if not pcbnew.ExportSpecctraDSN(board, dsn_path):
        raise SystemExit("DSN export failed")
    names = net_names(board)
    drop_pins(dsn_path, names, hand_routed_drops(board))
    canonical_dsn(dsn_path)
    print(f"prepare: {len(MAINS)} mains and {len(BUCK)} buck paths, wrote {dsn_path}")


def import_session(board_path, ses_path):
    """Only the import, in a process of its own: after ImportSpecctraSES, some of
    the board's lists come back from Python as untyped objects."""
    board = pcbnew.LoadBoard(board_path)
    if not pcbnew.ImportSpecctraSES(board, ses_path):
        raise SystemExit("SES import failed")
    board.Save(board_path)


def finish(board_path, ses_path):
    subprocess.run([sys.executable, os.path.abspath(__file__), "import", board_path, ses_path], check=True)
    board = pcbnew.LoadBoard(board_path)
    names = net_names(board)
    for t in board.GetTracks():
        if t.Type() == pcbnew.PCB_TRACE_T and t.GetWidth() < mm(MIN_TRACK):
            t.SetWidth(mm(MIN_TRACK))
    dangling = remove_dangling_vias(board)
    remove_dangling_tracks(board)
    # The USB socket's shell pads sit in a small pocket of pour at the edge: solid, not spokes
    for pad in board.FindFootprintByReference("J7").Pads():
        if pad.GetNumber() == "SH":
            pad.SetLocalZoneConnection(pcbnew.ZONE_CONNECTION_FULL)
    remove_zones(board, {FENCE_NAME, "GND top", "GND bottom"})
    add_gnd_pours(board, names)
    fill(board)
    stitched = add_stitching(board, names)
    for z in board.Zones():
        if not z.GetIsRuleArea():
            z.SetIslandRemovalMode(pcbnew.ISLAND_REMOVAL_MODE_ALWAYS)
    fill(board)
    board.Save(board_path)
    tracks = list(board.GetTracks())
    n_vias = sum(1 for t in tracks if t.Type() == pcbnew.PCB_VIA_T)
    print(f"finish: {len(tracks) - n_vias} track segments, {n_vias} vias "
          f"({stitched} of them ground stitching; {dangling} dangling removed), GND pours filled")


def main():
    steps = {"prepare": prepare, "import": import_session, "finish": finish}
    if len(sys.argv) != 4 or sys.argv[1] not in steps:
        raise SystemExit(__doc__)
    steps[sys.argv[1]](sys.argv[2], sys.argv[3])


if __name__ == "__main__":
    main()
