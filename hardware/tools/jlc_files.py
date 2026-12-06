#!/usr/bin/env python3
"""JLCPCB's BOM and CPL files, plus a parts list for jlc_quote.py.

Runs in KiCad's Python (pcbnew). hardware/tools/jlc_export.sh runs it.

    python3 jlc_files.py BOARD POS_CSV OUT_DIR

  bom.csv     Comment (the MPN), Designator, Footprint, LCSC Part #   (one line per LCSC part)
  cpl.csv     Designator, Mid X, Mid Y, Layer, Rotation     (from KiCad's position file)
  parts.json  per LCSC part: designators, SMD or through-hole, solder joints per board

Footprints without an LCSC field (mounting holes, test points) are left out: nothing to
place there.
"""
import csv
import json
import os
import sys

import pcbnew


def main():
    board_path, pos_path, out = sys.argv[1:4]
    board = pcbnew.LoadBoard(board_path)
    lines = {}
    for fp in sorted(board.GetFootprints(), key=lambda f: f.GetReference()):
        f = fp.GetField("LCSC")
        lcsc = f.GetText().strip() if f else ""
        if not lcsc:
            continue
        pads = [p for p in fp.Pads() if p.GetAttribute() != pcbnew.PAD_ATTRIB_NPTH and p.GetNumber()]
        tht = sum(1 for p in pads if p.GetAttribute() == pcbnew.PAD_ATTRIB_PTH)
        smd = sum(1 for p in pads if p.GetAttribute() == pcbnew.PAD_ATTRIB_SMD)
        line = lines.setdefault(lcsc, {"lcsc": lcsc, "value": fp.GetValue(), "footprint": str(fp.GetFPID().GetLibItemName()),
                                       "mpn": fp.GetField("MPN").GetText() if fp.GetField("MPN") else "",
                                       "refs": [], "kind": "SMD" if smd else "THT", "smd_joints": 0, "tht_joints": 0})
        line["refs"].append(fp.GetReference())
        line["smd_joints"] += smd
        line["tht_joints"] += tht
        if smd and tht:   # the USB socket: SMD pins plus through-hole shell tabs, placed by machine
            line["kind"] = "SMD"

    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, "bom.csv"), "w", newline="") as fh:
        w = csv.writer(fh)
        w.writerow(["Comment", "Designator", "Footprint", "LCSC Part #"])
        for ln in lines.values():
            comment = ln["mpn"].split(";")[0].strip() or ln["value"]
            w.writerow([comment, ",".join(ln["refs"]), ln["footprint"], ln["lcsc"]])

    wanted = {r for ln in lines.values() for r in ln["refs"]}
    with open(pos_path) as fh, open(os.path.join(out, "cpl.csv"), "w", newline="") as oh:
        w = csv.writer(oh)
        w.writerow(["Designator", "Mid X", "Mid Y", "Layer", "Rotation"])
        for row in csv.DictReader(fh):
            if row["Ref"] in wanted:
                w.writerow([row["Ref"], f'{float(row["PosX"]):.4f}mm', f'{float(row["PosY"]):.4f}mm',
                            "Top" if row["Side"] == "top" else "Bottom", f'{float(row["Rot"]):g}'])

    with open(os.path.join(out, "parts.json"), "w") as fh:
        json.dump(list(lines.values()), fh, indent=1)
    n_parts = sum(len(ln["refs"]) for ln in lines.values())
    print(f"{len(lines)} LCSC parts, {n_parts} placements: wrote bom.csv, cpl.csv, parts.json in {out}")


if __name__ == "__main__":
    main()
