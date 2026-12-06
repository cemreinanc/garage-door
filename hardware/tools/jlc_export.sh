#!/bin/sh
# Writes JLCPCB's order files for door-controller.kicad_pcb to hardware/jlcpcb/:
#   door-controller-gerbers.zip   Gerbers and drill files (upload as the PCB)
#   bom.csv, cpl.csv              parts list and placement (upload for PCB assembly)
#   parts.json                    input for tools/jlc_quote.py
#
#   ./hardware/tools/jlc_export.sh
set -eu
cd "$(dirname "$0")/.."
kicad() { docker run --rm --platform linux/amd64 -v "$PWD":/w -w /w kicad/kicad:10.0 "$@"; }

rm -rf .work/gerbers && mkdir -p .work/gerbers jlcpcb
kicad sh -c "
  kicad-cli pcb export gerbers --no-x2 --subtract-soldermask \
    -l F.Cu,B.Cu,F.Paste,B.Paste,F.Silkscreen,B.Silkscreen,F.Mask,B.Mask,Edge.Cuts \
    -o .work/gerbers/ door-controller.kicad_pcb >/dev/null &&
  kicad-cli pcb export drill --excellon-separate-th --excellon-oval-format alternate --excellon-units mm \
    -o .work/gerbers/ door-controller.kicad_pcb >/dev/null &&
  kicad-cli pcb export pos --side front --format csv --units mm -o .work/pos.csv door-controller.kicad_pcb >/dev/null &&
  python3 tools/jlc_files.py door-controller.kicad_pcb .work/pos.csv jlcpcb"
rm -f jlcpcb/door-controller-gerbers.zip
(cd .work/gerbers && zip -q -X ../../jlcpcb/door-controller-gerbers.zip ./*)
echo "gerbers: $(unzip -l jlcpcb/door-controller-gerbers.zip | tail -1)"
