#!/bin/sh
# Runs DRC on the candidate boards and renders them in 3D, using KiCad in Docker.
#   ./hardware/tools/render.sh                  DRC + renders of both boards as they are
#   ./hardware/tools/render.sh --place          first re-place them from tools/place_pcb.py
#                                               (overwrites hand edits in the .kicad_pcb files)
#   ./hardware/tools/render.sh [--place] compact   only one layout (wide or compact)
# The 3D models the boards use are fetched once from KiCad's library into
# hardware/.3dmodels (git-ignored). Renders go to hardware/renders/<layout>/.
set -eu
cd "$(dirname "$0")/.."
IMAGE=kicad/kicad:10.0
MODELS_URL=https://gitlab.com/kicad/libraries/kicad-packages3D/-/raw/master
run() { docker run --rm --platform linux/amd64 -v "$PWD":/w -w /w "$IMAGE" "$@"; }

PLACE=
if [ "${1:-}" = "--place" ]; then PLACE=1; shift; fi
LAYOUTS=${*:-wide compact}
board() { [ "$1" = wide ] && echo door-controller.kicad_pcb || echo "door-controller-$1.kicad_pcb"; }

if [ -n "$PLACE" ]; then
  run sh -c "kicad-cli sch export netlist --format kicadsexpr -o /tmp/door.net door-controller.kicad_sch >/dev/null &&
             python3 tools/place_pcb.py /tmp/door.net $LAYOUTS"
fi

# Fetch any 3D model the boards need that isn't cached yet.
mkdir -p .3dmodels
BOARDS=$(for l in $LAYOUTS; do board "$l"; done)
run python3 -c '
import sys, pcbnew
names = set()
for path in sys.argv[1:]:
    b = pcbnew.LoadBoard(path)
    names |= {m.m_Filename for f in b.GetFootprints() for m in f.Models()}
for m in sorted(names):
    if m.startswith("${KICAD10_3DMODEL_DIR}/"):
        print(m.split("}/", 1)[1])
' $BOARDS | while read -r model; do
  [ -s ".3dmodels/$model" ] && continue
  mkdir -p ".3dmodels/$(dirname "$model")"
  if ! curl -fsSL -o ".3dmodels/$model" "$MODELS_URL/$model"; then
    rm -f ".3dmodels/$model"
    echo "no 3D model in KiCad's library: $model" >&2
  fi
done

for l in $LAYOUTS; do
  b=$(board "$l")
  mkdir -p "renders/$l"
  echo "== $l ($b)"
  run sh -c "
    kicad-cli pcb drc --severity-all -o drc-$l.rpt $b >/dev/null
    grep -E '^\[' drc-$l.rpt | sed 's/\].*/]/' | sort | uniq -c
    R='kicad-cli pcb render -D KICAD10_3DMODEL_DIR=/w/.3dmodels --quality high --background opaque'
    \$R --side top -w 2400 -h 1840 -o renders/$l/top.png $b >/dev/null
    \$R --perspective --floor --rotate '-38,0,-28' --zoom 0.85 -w 2400 -h 1600 -o renders/$l/iso.png $b >/dev/null
    \$R --perspective --floor --rotate '-38,0,152' --zoom 0.85 -w 2400 -h 1600 -o renders/$l/iso-back.png $b >/dev/null
    \$R --side bottom -w 2400 -h 1840 -o renders/$l/bottom.png $b >/dev/null
  "
done
echo "renders in hardware/renders/"
