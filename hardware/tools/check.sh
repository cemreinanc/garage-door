#!/bin/sh
# Regenerates the draft schematic, upgrades it to KiCad 10's file format,
# runs ERC and exports a PDF and a BOM. Needs Docker; nothing else.
#   ./hardware/tools/check.sh          ERC + PDF + BOM
#   ./hardware/tools/check.sh --gen    regenerate from gen_schematic.py first
#                                      (overwrites hand edits in the .kicad_sch files)
set -eu
cd "$(dirname "$0")/.."
IMAGE=kicad/kicad:10.0
run() { docker run --rm --platform linux/amd64 -v "$PWD":/w -w /w "$IMAGE" "$@"; }
if [ "${1:-}" = "--gen" ]; then
  run python3 -I tools/gen_schematic.py --symbols /usr/share/kicad/symbols --out .
  run sh -c 'for f in *.kicad_sch; do kicad-cli sch upgrade --force "$f" >/dev/null; done'
fi
run sh -c '
  kicad-cli sch erc --severity-all --exit-code-violations -o erc.rpt door-controller.kicad_sch; s=$?
  kicad-cli sch export pdf -o door-controller.pdf door-controller.kicad_sch >/dev/null
  kicad-cli sch export bom --fields "Reference,Value,Footprint,MPN,Manufacturer,LCSC,\${QUANTITY}" \
    --labels "Refs,Value,Footprint,MPN,Manufacturer,LCSC,Qty" --group-by "Value,Footprint,MPN" \
    --ref-range-delimiter "" -o bom.csv door-controller.kicad_sch >/dev/null
  exit $s'
